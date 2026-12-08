/* Klytotech editor — Zone Map and Zone Settings panels.
 *
 * Zone Map: a 2D map of the world's cells on one Y layer (slider), each
 * cell coloured by its zone's tier (active, Full, LOD, not resident) with
 * the active zone outlined in the accent colour. Double-click a cell to
 * make it active (empty cells become implicit zones, created on the first
 * edit). Click the edge between two zones to cycle its level Full -> LOD ->
 * None (both directions; Shift edits only the direction away from the
 * active zone); overridden edges are drawn in their own colour so
 * overrides are easy to audit, and an edge whose two directions differ is
 * drawn as two lines, each on the side of the zone that direction leaves. Explicit links: with "Add link" on, drag
 * from a zone to another zone on the map to link them; dropping anywhere
 * else (or clicking a zone) opens a picker listing every zone of every
 * world, so links can cross worlds. Explicit links are drawn as arrows in
 * the override colour (an arrow stub with the target's name when the target
 * is in another world or layer), listed under the map with their level
 * (click to toggle Full / LOD) and a remove button. Every edge edit is one
 * undo step.
 *
 * Zone Settings: display name, overlap overrides per face (with a reset
 * back to the world's overlap), notes (kept in the world file's extras),
 * and Rebake HLOD. Name, edge, overlap and notes edits are undoable: one
 * step per drag of an overlap, per notes edit (when the field is left). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_links.h"
#include "kly/editor_undo.h"
#include "kly/log.h"
#include "kly/world.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

/* ---- undoable world edits ---- */

typedef struct EdgeCmd {
    KlyProject *p;
    KlyZoneKey a, b;
    bool symmetric;
    bool clear;            /* the edit removes the authored edge */
    uint8_t before_ab, before_ba, after;
    bool authored_ab, authored_ba;
} EdgeCmd;

static bool edge_authored(KlyProject *p, KlyZoneKey from, KlyZoneKey to, uint8_t *level) {
    KlyZoneEdgeVec v = { 0 };
    kly_project_zone_edges(p, from, &v);
    bool authored = false;
    *level = KLY_EDGE_NONE;
    kly_vec_foreach(KlyZoneEdge, e, &v) {
        if (e->to != to) continue;
        *level = e->level;
        authored = (e->sources & (KLY_EDGE_OVERRIDE | KLY_EDGE_EXPLICIT)) != 0;
    }
    kly_vec_free(&v);
    /* A spatial neighbour that is absent was overridden to None. */
    if (*level == KLY_EDGE_NONE && kly_project_zones_adjacent(p, from, to)) authored = true;
    return authored;
}

static void edge_restore(KlyProject *p, KlyZoneKey from, KlyZoneKey to, bool authored, uint8_t level) {
    if (authored) kly_project_edge_set(p, from, to, (KlyEdgeLevel)level);
    else kly_project_edge_clear(p, from, to);
}

static void edge_undo(void *d) {
    EdgeCmd *c = d;
    edge_restore(c->p, c->a, c->b, c->authored_ab, c->before_ab);
    if (c->symmetric) edge_restore(c->p, c->b, c->a, c->authored_ba, c->before_ba);
    if (ed_current) ed_zones_refresh(ed_current);
}

static void edge_redo(void *d) {
    EdgeCmd *c = d;
    if (c->clear) {
        kly_project_edge_clear(c->p, c->a, c->b);
        if (c->symmetric) kly_project_edge_clear(c->p, c->b, c->a);
    } else if (c->symmetric) {
        kly_project_edge_set_symmetric(c->p, c->a, c->b, (KlyEdgeLevel)c->after);
    } else {
        kly_project_edge_set(c->p, c->a, c->b, (KlyEdgeLevel)c->after);
    }
    if (ed_current) ed_zones_refresh(ed_current);
}

/* Sets an edge level as one undoable command. */
void ed_set_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level, bool symmetric);
void ed_set_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level, bool symmetric) {
    EdgeCmd *c = KLY_NEW(EdgeCmd);
    *c = (EdgeCmd){ .p = ed->project, .a = a, .b = b, .symmetric = symmetric, .after = (uint8_t)level };
    c->authored_ab = edge_authored(ed->project, a, b, &c->before_ab);
    c->authored_ba = edge_authored(ed->project, b, a, &c->before_ba);
    edge_redo(c);
    static const char *names[] = { "None", "LOD", "Full" };
    char label[64];
    snprintf(label, sizeof label, "Edge -> %s", names[level]);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = edge_redo, .undo = edge_undo,
                                                   .free = kly_free, .data = c });
    ed_zones_refresh(ed);
}

/* Removes an authored edge (explicit link or override) as one undo step. */
void ed_clear_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b);
void ed_clear_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b) {
    EdgeCmd *c = KLY_NEW(EdgeCmd);
    *c = (EdgeCmd){ .p = ed->project, .a = a, .b = b, .clear = true };
    c->authored_ab = edge_authored(ed->project, a, b, &c->before_ab);
    c->authored_ba = edge_authored(ed->project, b, a, &c->before_ba);
    edge_redo(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Remove link", .redo = edge_redo, .undo = edge_undo,
                                                   .free = kly_free, .data = c });
    ed_zones_refresh(ed);
}

/* Explicit link from `from` to `to` (one way), one undo step. */
static void add_link(KlyEditor *ed, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level) {
    if (!from || !to || from == to) return;
    ed_set_edge(ed, from, to, level, false);
    KlyWorld *w = NULL;
    char fq[KLY_ZONE_FQID_MAX] = "?";
    if (kly_project_zone_resolve(ed->project, to, &w) && w) kly_world_zone_fqid(w, to, fq, sizeof fq);
    ed_toast(ed, KUI_ICON_LINK " Linked to %s (%s)", fq, level == KLY_EDGE_FULL ? "Full" : "LOD");
}
typedef struct NameCmd {
    KlyWorld *w;
    KlyZoneKey z;
    char before[128], after[128];
} NameCmd;
static void name_undo(void *d) { NameCmd *c = d; kly_world_zone_set_display_name(c->w, c->z, c->before); }
static void name_redo(void *d) { NameCmd *c = d; kly_world_zone_set_display_name(c->w, c->z, c->after); }

static void rename_zone(KlyEditor *ed, KlyWorld *w, KlyZoneKey z, const char *name) {
    NameCmd *c = KLY_NEW(NameCmd);
    c->w = w;
    c->z = z;
    const char *old = kly_world_zone_display_name(w, z);
    snprintf(c->before, sizeof c->before, "%s", old ? old : "");
    snprintf(c->after, sizeof c->after, "%s", name);
    if (strcmp(c->before, c->after) == 0) {
        kly_free(c);
        return;
    }
    name_redo(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Rename zone", .redo = name_redo, .undo = name_undo,
                                                   .free = kly_free, .data = c });
}

typedef struct OverlapCmd {
    KlyWorld *w;
    KlyZoneKey z;
    uint32_t face;
    float before, after; /* < 0 = no override */
} OverlapCmd;
static void overlap_undo(void *d) { OverlapCmd *c = d; kly_world_zone_set_overlap(c->w, c->z, (KlyFace)c->face, c->before); }
static void overlap_redo(void *d) { OverlapCmd *c = d; kly_world_zone_set_overlap(c->w, c->z, (KlyFace)c->face, c->after); }

/* A face's override, or -1 when it uses the world's overlap. */
static float overlap_override(KlyWorld *w, KlyZoneKey z, uint32_t f) {
    return kly_world_zone_overlap_overridden(w, z, (KlyFace)f) ? kly_world_zone_overlap(w, z, (KlyFace)f) : -1.0f;
}

/* Records a change already applied as one undo step (nothing if none). */
static void overlap_record(KlyEditor *ed, KlyWorld *w, KlyZoneKey z, uint32_t f, float before) {
    float after = overlap_override(w, z, f);
    if (after == before) return;
    OverlapCmd *c = KLY_NEW(OverlapCmd);
    *c = (OverlapCmd){ w, z, f, before, after };
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = after < 0 ? "Reset overlap" : "Overlap", .redo = overlap_redo,
                                                   .undo = overlap_undo, .free = kly_free, .data = c });
}

/* Notes: applied as you type, one undo step when you leave the field. */
typedef struct NotesCmd {
    KlyWorld *w;
    char id[KLY_ZONE_ID_MAX];
    char *before, *after;
} NotesCmd;
static void set_notes(KlyWorld *w, const char *id, const char *text);
static void notes_undo(void *d) { NotesCmd *c = d; set_notes(c->w, c->id, c->before); }
static void notes_redo(void *d) { NotesCmd *c = d; set_notes(c->w, c->id, c->after); }
static void notes_free(void *d) {
    NotesCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

/* ---- map ---- */

static KlyZoneKey zone_of(KlyWorld *w, int x, int y, int z) { return kly_world_zone_at_cell(w, kly_iv3(x, y, z)); }

static ImU32 cell_color(KlyEditor *ed, KlyZoneKey z) {
    if (!z) return 0;
    if (z == ed->zones.active) return ed_alpha(tc(ed, ED_COL_ACCENT), 0.55f);
    switch (kly_editor_zone_tier(ed, z)) {
    case KLY_EDITOR_TIER_FULL: return ed_alpha(tc(ed, ED_COL_TIER_FULL), 0.6f);
    case KLY_EDITOR_TIER_LOD: return ed_alpha(tc(ed, ED_COL_TIER_LOD), 0.6f);
    default: return tc(ed, ED_COL_TIER_NONE);
    }
}

static void cycle_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b, bool one_way) {
    uint8_t lvl = 0;
    edge_authored(ed->project, a, b, &lvl);
    KlyEdgeLevel next = lvl == KLY_EDGE_FULL ? KLY_EDGE_LOD : lvl == KLY_EDGE_LOD ? KLY_EDGE_NONE : KLY_EDGE_FULL;
    ed_set_edge(ed, a, b, next, !one_way);
}

/* One direction's marker: a line along the border (broken for None, with a
 * ring for LOD), thicker in the override colour when authored. */
static void edge_line(KlyEditor *ed, ImDrawList *dl, ImVec2 q0, ImVec2 q1, uint8_t lvl, bool authored) {
    ImU32 col = authored ? tc(ed, ED_COL_EDGE_OVERRIDE)
                : lvl == KLY_EDGE_FULL ? tc(ed, ED_COL_TIER_FULL) : tc(ed, ED_COL_TIER_LOD);
    float thick = authored ? 4.0f : 2.0f;
    ImVec2 m = ed_v2((q0.x + q1.x) * 0.5f, (q0.y + q1.y) * 0.5f);
    if (lvl == KLY_EDGE_NONE) {
        /* dashed: cut off */
        ImDrawList_AddLine(dl, q0, ed_v2((q0.x + m.x) / 2, (q0.y + m.y) / 2), col, thick);
        ImDrawList_AddLine(dl, ed_v2((q1.x + m.x) / 2, (q1.y + m.y) / 2), q1, col, thick);
    } else {
        ImDrawList_AddLine(dl, q0, q1, col, thick);
        if (lvl == KLY_EDGE_LOD) ImDrawList_AddCircle(dl, m, 3.0f, col, 8, 1.5f);
    }
}

/* A zone's name on the map's tooltips: its display name, else its ID. */
static void zone_label(KlyEditor *ed, KlyZoneKey z, char *buf, size_t cap) {
    KlyWorld *w = NULL;
    snprintf(buf, cap, "?");
    if (!kly_project_zone_resolve(ed->project, z, &w) || !w) return;
    const char *dn = kly_world_zone_display_name(w, z);
    if (dn && dn[0]) snprintf(buf, cap, "%s", dn);
    else kly_zone_id_format(kly_world_zone_anchor(w, z), buf, cap);
}

/* Draws the marker on the edge between cells and handles a click on it.
 * `toward_b` points from a's cell into b's. When the two directions
 * differ, each is drawn on its own side of the border: the line in a's
 * cell is what a loads of b, the one in b's cell what b loads of a. */
static void edge_marker(KlyEditor *ed, ImDrawList *dl, ImVec2 p0, ImVec2 p1, ImVec2 toward_b, KlyZoneKey a,
                        KlyZoneKey b, ImVec2 mouse, bool clicked, bool *consumed) {
    uint8_t lvl = 0, lvl_ba = 0;
    bool authored = edge_authored(ed->project, a, b, &lvl);
    bool authored_ba = edge_authored(ed->project, b, a, &lvl_ba);
    bool same = lvl == lvl_ba && authored == authored_ba;
    ImVec2 m = ed_v2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
    ImVec2 q0 = ed_v2(m.x + (p0.x - m.x) * 0.6f, m.y + (p0.y - m.y) * 0.6f);
    ImVec2 q1 = ed_v2(m.x + (p1.x - m.x) * 0.6f, m.y + (p1.y - m.y) * 0.6f);
    if (same) {
        edge_line(ed, dl, q0, q1, lvl, authored);
    } else {
        float o = 4.0f;
        ImVec2 da = ed_v2(-toward_b.x * o, -toward_b.y * o), db = ed_v2(toward_b.x * o, toward_b.y * o);
        edge_line(ed, dl, ed_v2(q0.x + da.x, q0.y + da.y), ed_v2(q1.x + da.x, q1.y + da.y), lvl, authored);
        edge_line(ed, dl, ed_v2(q0.x + db.x, q0.y + db.y), ed_v2(q1.x + db.x, q1.y + db.y), lvl_ba, authored_ba);
    }
    char an[96];
    snprintf(an, sizeof an, "zonemap.edge.%llx.%llx", (unsigned long long)a, (unsigned long long)b);
    ed_kui_anchor_rect(an, m.x - 3, m.y - 3, 6, 6);
    if (clicked && !*consumed && fabsf(mouse.x - m.x) < 6 && fabsf(mouse.y - m.y) < 6) {
        bool one_way = igGetIO_Nil()->KeyShift;
        KlyZoneKey from = a, to = b;
        if (one_way && b == ed->zones.active) { from = b; to = a; }
        cycle_edge(ed, from, to, one_way);
        *consumed = true;
    }
    if (fabsf(mouse.x - m.x) < 6 && fabsf(mouse.y - m.y) < 6) {
        static const char *names[] = { "None", "LOD", "Full" };
        if (same) {
            snprintf(ed->tooltip, sizeof ed->tooltip,
                     "Edge %s%s: click to cycle Full > LOD > None (Shift: one direction)", names[lvl],
                     authored ? " (override)" : "");
        } else {
            char na[48], nb[48];
            zone_label(ed, a, na, sizeof na);
            zone_label(ed, b, nb, sizeof nb);
            snprintf(ed->tooltip, sizeof ed->tooltip,
                     "Edge %s > %s: %s%s, %s > %s: %s%s: click to cycle Full > LOD > None (Shift: one direction)", na,
                     nb, names[lvl], authored ? " (override)" : "", nb, na, names[lvl_ba],
                     authored_ba ? " (override)" : "");
        }
        igSetTooltip("%s", ed->tooltip);
    }
}

/* Picker: every zone of every world but the source, filtered by text. */
static void link_picker(KlyEditor *ed) {
    if (!igBeginPopup("add_link", 0)) return;
    KlyZoneKey from = ed->zone_link_from ? ed->zone_link_from : ed->zones.active;
    char src[KLY_ZONE_FQID_MAX] = "?";
    KlyWorld *sw = NULL;
    if (kly_project_zone_resolve(ed->project, from, &sw) && sw) kly_world_zone_fqid(sw, from, src, sizeof src);
    kui_heading(KUI_ICON_LINK "  Link to zone");
    kui_text_dim("from %s", src);
    if (igIsWindowAppearing()) {
        ed->zone_link_filter[0] = 0;
        igSetKeyboardFocusHere(0);
    }
    igSetNextItemWidth(260);
    igInputTextWithHint("##linkfilter", KUI_ICON_SEARCH " Filter zones", ed->zone_link_filter, sizeof ed->zone_link_filter, 0,
                        NULL, NULL);
    ed_kui_anchor("zonemap.link_filter");
    igBeginChild_Str("##linkzones", ed_v2(320, 240), 0, 0);
    for (uint32_t wi = 0; wi < kly_project_world_count(ed->project); wi++) {
        KlyWorld *w = kly_project_world_at(ed->project, wi);
        bool header = false;
        for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
            KlyZoneKey z = kly_world_zone_at(w, i);
            if (z == from) continue;
            char fq[KLY_ZONE_FQID_MAX], label[200];
            kly_world_zone_fqid(w, z, fq, sizeof fq);
            const char *dn = kly_world_zone_display_name(w, z);
            snprintf(label, sizeof label, "%s%s%s", fq, dn && dn[0] ? "  " : "", dn ? dn : "");
            if (ed->zone_link_filter[0] && !strstr(label, ed->zone_link_filter)) continue;
            if (!header) {
                kui_text_accent(KUI_ICON_GLOBE " %s", kly_world_display_name(w));
                header = true;
            }
            char id[220];
            snprintf(id, sizeof id, "%s##l%llx", label, (unsigned long long)z);
            if (igSelectable_Bool(id, false, 0, ed_v2(0, 0))) {
                add_link(ed, from, z, ed->zone_link_lod ? KLY_EDGE_LOD : KLY_EDGE_FULL);
                ed->zone_link_from = 0;
                igCloseCurrentPopup();
            }
            ed_kui_anchor(fq);
        }
    }
    igEndChild();
    igEndPopup();
}

/* Arrowhead at b pointing away from a. */
static void arrow(ImDrawList *dl, ImVec2 a, ImVec2 b, ImU32 col, float thick) {
    ImDrawList_AddLine(dl, a, b, col, thick);
    float dx = b.x - a.x, dy = b.y - a.y, len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f) return;
    dx /= len, dy /= len;
    float s = 7.0f + thick;
    ImVec2 l = ed_v2(b.x - dx * s - dy * s * 0.55f, b.y - dy * s + dx * s * 0.55f);
    ImVec2 r = ed_v2(b.x - dx * s + dy * s * 0.55f, b.y - dy * s - dx * s * 0.55f);
    ImDrawList_AddTriangleFilled(dl, b, l, r, col);
}

void ed_zonemap_panel(KlyEditor *ed, void *user) {
    (void)user;
    KlyWorld *w = ed->zones.world;
    if (!ed->project || !w) return;
    /* Layer slider (Y) and zoom. */
    if (ed->first_frame || ed->zone_map_zoom <= 0) ed->zone_map_zoom = 1;
    igSetNextItemWidth(120);
    igSliderInt("Layer Y", &ed->zone_map_layer, -16, 16, "y %d", 0);
    ed_kui_anchor("zonemap.layer");
    igSameLine(0, 12);
    if (kui_icon_button(KUI_ICON_LINK, "Add link: drag from a zone to the zone to link (drop elsewhere for a list of every "
                                       "zone, in any world)", ed->zone_link_mode)) {
        ed->zone_link_mode = !ed->zone_link_mode;
        ed->zone_link_from = 0;
    }
    ed_kui_anchor("zonemap.add_link");
    igSameLine(0, 4);
    igSetNextItemWidth(64);
    static const char *levels[2] = { "Full", "LOD" };
    if (igBeginCombo("##linklevel", levels[ed->zone_link_lod ? 1 : 0], 0)) {
        for (int i = 0; i < 2; i++)
            if (igSelectable_Bool(levels[i], (ed->zone_link_lod ? 1 : 0) == i, 0, ed_v2(0, 0))) ed->zone_link_lod = i == 1;
        igEndCombo();
    }
    /* every link of the project, portal links too, in a list (on the same
     * row when the panel is wide enough for it) */
    {
        float end = igGetItemRectMax().x + 4 + igCalcTextSize("Links...", NULL, false, -1).x + igGetStyle()->FramePadding.x * 2;
        if (end <= igGetWindowPos().x + igGetWindowWidth() - igGetStyle()->WindowPadding.x) igSameLine(0, 4);
    }
    if (kui_button("Links...")) kly_editor_show_panel(ed, "Links", true);
    kui_tooltip("Opens the Links panel: every link and portal link of the project, to change or remove");
    ed_kui_anchor("zonemap.links_panel");
    link_picker(ed);
    igSameLine(0, 12);
    ed_zonecells_toolbar(ed);
    igSameLine(0, 12);
    if (kui_button(KUI_ICON_HOUSE " Active")) {
        ed->zone_map_layer = ed->zones.anchor.y;
        ed->zone_map_pan = kly_v2(0, 0);
    }
    /* Canvas. */
    ImVec2 pos = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    avail.y = KLY_MAX(avail.y - igGetFrameHeight() * 2.5f, 60.0f);
    igInvisibleButton("zonemap.canvas", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    bool hovered = igIsItemHovered(0);
    ImGuiIO *io = igGetIO_Nil();
    if (hovered && igIsMouseDragging(ImGuiMouseButton_Middle, 0)) {
        ed->zone_map_pan.x += io->MouseDelta.x;
        ed->zone_map_pan.y += io->MouseDelta.y;
    }
    if (hovered && io->MouseWheel != 0) ed->zone_map_zoom = KLY_CLAMP(ed->zone_map_zoom * (io->MouseWheel > 0 ? 1.15f : 0.87f), 0.3f, 4.0f);
    ImDrawList *dl = igGetWindowDrawList();
    ImDrawList_PushClipRect(dl, pos, ed_v2(pos.x + avail.x, pos.y + avail.y), true);
    ImDrawList_AddRectFilled(dl, pos, ed_v2(pos.x + avail.x, pos.y + avail.y), tc(ed, ED_COL_VIEWPORT_BG), 0, 0);
    float cs = 30.0f * ed->zone_map_zoom * ed->scale;
    ImVec2 centre = ed_v2(pos.x + avail.x * 0.5f + ed->zone_map_pan.x, pos.y + avail.y * 0.5f + ed->zone_map_pan.y);
    int ay = ed->zone_map_layer;
    int ax = ed->zones.anchor.x, az = ed->zones.anchor.z;
    int rx = (int)(avail.x / cs / 2) + 2, rz = (int)(avail.y / cs / 2) + 2;
    int ox = ax - (int)floorf(ed->zone_map_pan.x / cs), oz = az - (int)floorf(ed->zone_map_pan.y / cs);
    ImVec2 mouse = igGetMousePos();
    bool clicked = hovered && igIsMouseClicked_Bool(0, false);
    bool dbl = hovered && igIsMouseDoubleClicked_Nil(0);
    bool consumed = false;
    bool linking = ed->zone_link_mode;
    KlyZoneKey under = 0;      /* zone of the cell under the mouse */
    ImVec2 link_src = { 0, 0 };
#define CELL_MIN(cx_, cz_) ed_v2(centre.x + ((float)((cx_) - ax) - 0.5f) * cs, centre.y + ((float)((cz_) - az) - 0.5f) * cs)
    for (int z = oz - rz; z <= oz + rz; z++) {
        for (int x = ox - rx; x <= ox + rx; x++) {
            ImVec2 a = CELL_MIN(x, z), b = ed_v2(a.x + cs, a.y + cs);
            KlyZoneKey zk = zone_of(w, x, ay, z);
            ImU32 fill = cell_color(ed, zk);
            bool is_active = (zk && zk == ed->zones.active) ||
                             (ed->zones.implicit && x == ax && ay == ed->zones.anchor.y && z == az);
            if (is_active && !zk) fill = ed_alpha(tc(ed, ED_COL_ACCENT), 0.25f);
            if (fill) ImDrawList_AddRectFilled(dl, ed_v2(a.x + 1, a.y + 1), ed_v2(b.x - 1, b.y - 1), fill, 2, 0);
            ImDrawList_AddRect(dl, a, b, ed_alpha(tc(ed, ED_COL_BORDER), 0.5f), 0, 1.0f, 0);
            char an[64];
            snprintf(an, sizeof an, "zonemap.cell.%d.%d", x, z);
            ed_kui_anchor_rect(an, a.x, a.y, cs, cs);
            bool inside = mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y;
            if (inside && hovered) under = zk;
            if (linking && zk && zk == ed->zone_link_from && !(link_src.x || link_src.y))
                link_src = ed_v2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
            if (ed_zonecells_marked(ed, kly_iv3(x, ay, z)))
                ImDrawList_AddRect(dl, ed_v2(a.x + 3, a.y + 3), ed_v2(b.x - 3, b.y - 3), tc(ed, ED_COL_EDGE_OVERRIDE), 2, 0, 2.0f);
            if (clicked && inside && zk && ed_ref_picking_zone(ed)) {
                ed_ref_pick_zone(ed, zk); /* an Inspector reference pick */
                consumed = true;
            } else if (clicked && inside && !linking && ed->zones.cell_tool != ED_CELL_TOOL_NONE) {
                ed_zonecells_map_click(ed, kly_iv3(x, ay, z));
                consumed = true;
            } else if (dbl && inside && !linking) {
                kly_editor_set_active_zone(ed, kly_world_key(w), kly_iv3(x, ay, z));
            }
        }
    }
    /* Active outline (per cell of the active zone, outer borders only). */
    for (int z = oz - rz; z <= oz + rz; z++) {
        for (int x = ox - rx; x <= ox + rx; x++) {
            KlyZoneKey zk = zone_of(w, x, ay, z);
            bool act = (zk && zk == ed->zones.active) ||
                       (ed->zones.implicit && x == ax && ay == ed->zones.anchor.y && z == az);
            if (!act) continue;
            ImVec2 a = CELL_MIN(x, z), b = ed_v2(a.x + cs, a.y + cs);
            ImU32 c = tc(ed, ED_COL_ACCENT);
            int nb[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
            for (int k = 0; k < 4; k++) {
                KlyZoneKey n = zone_of(w, x + nb[k][0], ay, z + nb[k][1]);
                if (n && n == zk) continue;
                ImVec2 p0 = k == 1 ? ed_v2(b.x, a.y) : k == 3 ? ed_v2(a.x, b.y) : a;
                ImVec2 p1 = k == 0 ? ed_v2(a.x, b.y) : k == 2 ? ed_v2(b.x, a.y) : b;
                ImDrawList_AddLine(dl, p0, p1, c, 3.0f);
            }
        }
    }
    /* Edges between different zones (right and down neighbours). */
    for (int z = oz - rz; z <= oz + rz; z++) {
        for (int x = ox - rx; x <= ox + rx; x++) {
            KlyZoneKey zk = zone_of(w, x, ay, z);
            if (!zk) continue;
            ImVec2 a = CELL_MIN(x, z), b = ed_v2(a.x + cs, a.y + cs);
            KlyZoneKey r = zone_of(w, x + 1, ay, z), d = zone_of(w, x, ay, z + 1);
            if (r && r != zk) edge_marker(ed, dl, ed_v2(b.x, a.y), b, ed_v2(1, 0), zk, r, mouse, clicked && !linking, &consumed);
            if (d && d != zk) edge_marker(ed, dl, ed_v2(a.x, b.y), b, ed_v2(0, 1), zk, d, mouse, clicked && !linking, &consumed);
        }
    }
    /* Explicit links of the zones on this layer: arrows in the override colour. */
    {
        ImU32 oc = tc(ed, ED_COL_EDGE_OVERRIDE);
        for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
            KlyZoneKey zk = kly_world_zone_at(w, i);
            KlyIVec3 an = kly_world_zone_anchor(w, zk);
            if (an.y != ay) continue;
            KlyZoneEdgeVec v = { 0 };
            kly_project_zone_edges(ed->project, zk, &v);
            kly_vec_foreach(KlyZoneEdge, e, &v) {
                if (!(e->sources & KLY_EDGE_EXPLICIT)) continue;
                int acx = an.x, acz = an.z;
                ImVec2 a = CELL_MIN(acx, acz);
                ImVec2 from = ed_v2(a.x + cs * 0.5f, a.y + cs * 0.5f);
                bool lod = e->level == KLY_EDGE_LOD;
                float thick = lod ? 2.0f : 3.0f;
                KlyIVec3 tn = e->to_world ? kly_world_zone_anchor(e->to_world, e->to) : kly_iv3(0, 0, 0);
                if (e->to_world == w && tn.y == ay) {
                    int tcx = tn.x, tcz = tn.z;
                    ImVec2 ta = CELL_MIN(tcx, tcz);
                    ImVec2 to = ed_v2(ta.x + cs * 0.5f, ta.y + cs * 0.5f);
                    /* stop at the target cell's edge */
                    float dx = to.x - from.x, dy = to.y - from.y, len = sqrtf(dx * dx + dy * dy);
                    if (len > cs * 0.4f) to = ed_v2(to.x - dx / len * cs * 0.3f, to.y - dy / len * cs * 0.3f);
                    arrow(dl, from, to, oc, thick);
                } else {
                    /* another world or layer: a stub with the target's id */
                    ImVec2 to = ed_v2(from.x + cs * 0.9f, from.y - cs * 0.9f);
                    arrow(dl, from, to, oc, thick);
                    char fq[KLY_ZONE_FQID_MAX];
                    if (e->to_world) kly_world_zone_fqid(e->to_world, e->to, fq, sizeof fq);
                    else snprintf(fq, sizeof fq, "?");
                    ImDrawList_AddText_Vec2(dl, ed_v2(to.x + 3, to.y - igGetTextLineHeight()), oc, fq, NULL);
                }
            }
            kly_vec_free(&v);
        }
    }
    /* Portal links of the zones on this layer (ed_portals.c): arrows in the
     * success colour (both heads for two-way links), stubs with the far
     * zone's id for other worlds and layers. */
    {
        ImU32 pc = tc(ed, ED_COL_SUCCESS);
        EdPortalLinkVec links = { 0 };
        ed_portal_links(ed, &links);
        kly_vec_foreach(EdPortalLink, l, &links) {
            KlyWorld *wa = NULL, *wb = NULL;
            kly_project_zone_resolve(ed->project, l->za, &wa);
            kly_project_zone_resolve(ed->project, l->zb, &wb);
            for (int side = 0; side < 2; side++) {
                KlyWorld *ws = side ? wb : wa, *wo = side ? wa : wb;
                KlyZoneKey zs = side ? l->zb : l->za, zo = side ? l->za : l->zb;
                if (ws != w || !ws) continue;
                KlyIVec3 an = kly_world_zone_anchor(w, zs);
                if (an.y != ay) continue;
                int acx = an.x, acz = an.z;
                ImVec2 a = CELL_MIN(acx, acz);
                ImVec2 from = ed_v2(a.x + cs * 0.5f, a.y + cs * 0.62f);
                KlyIVec3 tn = wo ? kly_world_zone_anchor(wo, zo) : kly_iv3(0, 0, 0);
                if (wo == w && tn.y == ay) {
                    if (side) continue; /* drawn once, from a */
                    int tcx = tn.x, tcz = tn.z;
                    ImVec2 ta = CELL_MIN(tcx, tcz);
                    ImVec2 to = ed_v2(ta.x + cs * 0.5f, ta.y + cs * 0.62f);
                    if (zs == zo) to = ed_v2(from.x + cs * 0.3f, from.y);
                    arrow(dl, from, to, pc, 2.0f);
                    if (!l->one_way) arrow(dl, to, from, pc, 2.0f);
                } else {
                    ImVec2 to = ed_v2(from.x + cs * 0.9f, from.y + cs * 0.6f);
                    if (side == 0 || !l->one_way) arrow(dl, from, to, pc, 2.0f);
                    else arrow(dl, to, from, pc, 2.0f);
                    char fq[KLY_ZONE_FQID_MAX];
                    if (wo) kly_world_zone_fqid(wo, zo, fq, sizeof fq);
                    else snprintf(fq, sizeof fq, "?");
                    ImDrawList_AddText_Vec2(dl, ed_v2(to.x + 3, to.y), pc, fq, NULL);
                }
            }
        }
        kly_vec_free(&links);
    }
    /* Link drag: press on a zone, release on another (or anywhere for the picker). */
    if (linking) {
        if (clicked && under && !consumed) {
            ed->zone_link_from = under;
            consumed = true;
        }
        if (ed->zone_link_from && (link_src.x || link_src.y) && igIsMouseDown_Nil(0))
            arrow(dl, link_src, mouse, tc(ed, ED_COL_EDGE_OVERRIDE), 2.5f);
        if (ed->zone_link_from && igIsMouseReleased_Nil(0)) {
            if (under && under != ed->zone_link_from) {
                add_link(ed, ed->zone_link_from, under, ed->zone_link_lod ? KLY_EDGE_LOD : KLY_EDGE_FULL);
                ed->zone_link_from = 0;
            } else {
                igOpenPopup_Str("add_link", 0); /* keeps zone_link_from as the source */
            }
        }
        if (hovered && igIsMouseClicked_Bool(1, false)) {
            ed->zone_link_mode = false;
            ed->zone_link_from = 0;
        }
        ImDrawList_AddText_Vec2(dl, ed_v2(pos.x + 8, pos.y + 6), tc(ed, ED_COL_EDGE_OVERRIDE),
                                KUI_ICON_LINK "  Drag from a zone to the zone to link (right-click: done)", NULL);
    }
#undef CELL_MIN
    ImDrawList_PopClipRect(dl);
    /* Legend and explicit links of the active zone. */
    ImU32 lc[5] = { tc(ed, ED_COL_ACCENT), tc(ed, ED_COL_TIER_FULL), tc(ed, ED_COL_TIER_LOD), tc(ed, ED_COL_EDGE_OVERRIDE),
                    tc(ed, ED_COL_SUCCESS) };
    const char *ln[5] = { "Active", "Full", "LOD", "Override", "Portal" };
    for (int i = 0; i < 5; i++) {
        if (i) igSameLine(0, 10);
        ImVec2 p = igGetCursorScreenPos();
        float s = igGetTextLineHeight() * 0.7f;
        ImDrawList_AddRectFilled(dl, ed_v2(p.x, p.y + s * 0.25f), ed_v2(p.x + s, p.y + s * 1.25f), lc[i], 2, 0);
        igDummy(ed_v2(s + 2, s));
        igSameLine(0, 4);
        kui_text_dim("%s", ln[i]);
    }
    if (!ed->zones.implicit) {
        KlyZoneEdgeVec v = { 0 };
        kly_project_zone_edges(ed->project, ed->zones.active, &v);
        kly_vec_foreach(KlyZoneEdge, e, &v) {
            if (!(e->sources & KLY_EDGE_EXPLICIT)) continue;
            char fq[KLY_ZONE_FQID_MAX], an[KLY_ZONE_FQID_MAX + 32];
            kly_world_zone_fqid(e->to_world, e->to, fq, sizeof fq);
            /* buttons first, so a narrow panel never hides them */
            igPushID_Str(fq);
            KlyZoneKey to = e->to;
            bool full = e->level == KLY_EDGE_FULL;
            if (igSmallButton(full ? "Full" : "LOD")) {
                ed_set_edge(ed, ed->zones.active, to, full ? KLY_EDGE_LOD : KLY_EDGE_FULL, false);
                igPopID();
                break;
            }
            snprintf(an, sizeof an, "zonemap.link.level.%s", fq);
            ed_kui_anchor(an);
            igSameLine(0, 4);
            if (igSmallButton(KUI_ICON_TRASH)) {
                ed_clear_edge(ed, ed->zones.active, to);
                igPopID();
                break;
            }
            snprintf(an, sizeof an, "zonemap.link.remove.%s", fq);
            ed_kui_anchor(an);
            igSameLine(0, 8);
            igPushStyleColor_U32(ImGuiCol_Text, tc(ed, ED_COL_EDGE_OVERRIDE));
            kui_text(KUI_ICON_LINK " %s", fq);
            igPopStyleColor(1);
            igPopID();
        }
        kly_vec_free(&v);
        /* the active zone's portal links (edited in the Links panel and
         * the portals' Inspector) */
        EdPortalLinkVec links = { 0 };
        ed_portal_links(ed, &links);
        kly_vec_foreach(EdPortalLink, l, &links) {
            if (l->za != ed->zones.active && l->zb != ed->zones.active) continue;
            char la[200], lb[200], an[64];
            igPushID_Int((int)(l->a ^ (l->a >> 32)));
            if (igSmallButton(KUI_ICON_TRASH)) {
                kly_editor_unlink_portal(ed, l->a);
                igPopID();
                break;
            }
            snprintf(an, sizeof an, "zonemap.portal.unlink.%llu", (unsigned long long)l->a);
            ed_kui_anchor(an);
            igSameLine(0, 8);
            igPushStyleColor_U32(ImGuiCol_Text, tc(ed, ED_COL_SUCCESS));
            kui_text(KUI_ICON_LINK " %s %s %s", ed_portal_label(ed, l->a, la, sizeof la), l->one_way ? "->" : "<->",
                     ed_portal_label(ed, l->b, lb, sizeof lb));
            igPopStyleColor(1);
            igPopID();
        }
        kly_vec_free(&links);
    }
}

/* ---- zone settings ---- */

static const char *notes_of(KlyWorld *w, const char *id) {
    KlyKdlDoc *x = kly_world_extras(w);
    kly_kdl_foreach_child(&x->root, n) {
        if (strcmp(n->name, "zone-notes") == 0 && strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), id) == 0)
            return kly_kdl_as_str(kly_kdl_get_arg(n, 1), "");
    }
    return "";
}

static void set_notes_locked(KlyWorld *w, const char *id, const char *text) {
    KlyKdlDoc *x = kly_world_extras(w);
    KlyKdlNode *found = NULL;
    for (KlyKdlNode *n = x->root.first_child; n; n = n->next)
        if (strcmp(n->name, "zone-notes") == 0 && strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""), id) == 0) found = n;
    if (!found) {
        found = kly_kdl_add(x, &x->root, "zone-notes");
        kly_kdl_arg(x, found, kly_kdl_str(x, id));
        kly_kdl_arg(x, found, kly_kdl_str(x, text));
        return;
    }
    /* second argument */
    KlyKdlEntry *e = found->entries;
    while (e && e->key) e = e->next;
    if (e) e = e->next;
    while (e && e->key) e = e->next;
    if (e) e->value = kly_kdl_str(x, text);
}

static void set_notes(KlyWorld *w, const char *id, const char *text) {
    kly_project_write_lock(kly_world_project(w)); /* loader jobs read the extras */
    set_notes_locked(w, id, text);
    kly_project_write_unlock(kly_world_project(w));
}

void ed_zone_settings_panel(KlyEditor *ed, void *user) {
    (void)user;
    KlyWorld *w = ed->zones.world;
    if (!ed->project || !w) return;
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    kui_text_accent(KUI_ICON_CUBE " %s", id);
    if (ed->zones.implicit) {
        kui_text_dim("Empty cell (no zone yet). Edit anything here to create it.");
        if (kui_button(KUI_ICON_PLUS " Create zone")) ed_zones_materialize_active(ed);
        return;
    }
    KlyZoneKey z = ed->zones.active;
    static char name[128], notes[1024];
    static KlyZoneKey shown;
    if (shown != z || !igIsAnyItemActive()) {
        const char *dn = kly_world_zone_display_name(w, z);
        snprintf(name, sizeof name, "%s", dn ? dn : "");
        snprintf(notes, sizeof notes, "%s", notes_of(w, id));
        shown = z;
    }
    if (kui_props_begin("zone")) {
        kui_prop_text("Display name", name, sizeof name);
        if (kui_edit_finished() || (igIsItemDeactivated() && igIsItemEdited())) {
            rename_zone(ed, w, z, name);
            ed_zones_mark_dirty(ed, z);
        }
        kui_prop_readonly("Location ID", "%s", id);
        kui_copy_button("zone.location.copy", id);
        char fq[KLY_ZONE_FQID_MAX];
        kly_zone_fqid_format(kly_world_key(w), ed->zones.anchor, fq, sizeof fq);
        kui_prop_readonly("Full ID", "%s", fq);
        kui_copy_button("zone.fqid.copy", fq);
        /* The number zone-reference fields hold (KLY_ZONE_REF). */
        kui_prop_id("Zone key", z);
        uint32_t nc = 0;
        kly_world_zone_cells(w, z, &nc);
        kui_prop_readonly("Cells", "%u", nc);
        static const char *faces[6] = { "Overlap -X", "Overlap +X", "Overlap -Y", "Overlap +Y", "Overlap -Z", "Overlap +Z" };
        /* A drag applies live and is one undo step when it ends; an
         * overridden face has a reset button back to the world's overlap. */
        static KlyZoneKey drag_zone;
        static uint32_t drag_face;
        static float drag_before;
        for (uint32_t f = 0; f < 6; f++) {
            double v = kly_world_zone_overlap(w, z, (KlyFace)f);
            double shown_v = v;
            float prior = overlap_override(w, z, f);
            bool overridden = prior >= 0;
            igPushID_Int((int)f);
            kui_prop_label(faces[f], NULL);
            if (overridden) igSetNextItemWidth(-(igGetFrameHeight() + 6));
            bool changed = kui_prop_float(NULL, &v, 0.25, 0.0, 64.0, "m");
            ed_kui_anchor(faces[f]);
            if (kui_edit_started()) {
                drag_zone = z;
                drag_face = f;
                drag_before = prior;
            }
            if (changed && v != shown_v) {
                kly_world_zone_set_overlap(w, z, (KlyFace)f, (float)v);
                ed_zones_mark_dirty(ed, z);
            }
            if (kui_edit_finished()) {
                overlap_record(ed, w, z, f, drag_zone == z && drag_face == f ? drag_before : prior);
                drag_zone = 0;
            }
            if (overridden) {
                igSameLine(0, 6);
                char an[48];
                snprintf(an, sizeof an, "%s.reset", faces[f]);
                if (igButton(KUI_ICON_UNDO, ed_v2(igGetFrameHeight(), igGetFrameHeight()))) {
                    kly_world_zone_set_overlap(w, z, (KlyFace)f, -1.0f);
                    overlap_record(ed, w, z, f, prior);
                    ed_zones_mark_dirty(ed, z);
                }
                ed_kui_anchor(an);
                kui_tooltip("Back to the world's overlap");
            }
            igPopID();
        }
        kui_prop_label("Notes", NULL);
        static char notes_before[sizeof notes];
        bool notes_changed =
            igInputTextMultiline("##notes", notes, sizeof notes, ed_v2(-FLT_MIN, igGetTextLineHeight() * 4), 0, NULL, NULL);
        ed_kui_anchor("Notes");
        if (igIsItemActivated()) snprintf(notes_before, sizeof notes_before, "%s", notes_of(w, id));
        if (notes_changed) set_notes(w, id, notes);
        if (igIsItemDeactivated() && strcmp(notes_before, notes_of(w, id)) != 0) {
            NotesCmd *c = KLY_NEW(NotesCmd);
            c->w = w;
            snprintf(c->id, sizeof c->id, "%s", id);
            c->before = kly_strdup(notes_before);
            c->after = kly_strdup(notes_of(w, id));
            kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Zone notes", .redo = notes_redo, .undo = notes_undo,
                                                           .free = notes_free, .data = c });
        }
        kui_props_end();
    }
    ed_zonecells_settings(ed);
    ed_gen_zone_settings(ed);
    EdResident *r = ed_zones_find(ed, z);
    if (kui_button(KUI_ICON_CUBES " Rebake HLOD")) ed_zones_rebake(ed, z);
    igSameLine(0, -1);
    if (r && r->hlod_stale) kui_text_accent(KUI_ICON_WARNING " HLOD stale (queued)");
    else if (r) kui_text_dim("HLOD: %u triangles, error %.3f m", r->hlod_triangles, (double)r->hlod_error);
    if (r && r->dirty) kui_text_dim(KUI_ICON_SAVE " Unsaved changes");
}
