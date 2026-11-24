/* Klytotech editor — Zone Map and Zone Settings panels.
 *
 * Zone Map: a 2D map of the world's cells on one Y layer (slider), each
 * cell coloured by its zone's tier (active, Full, LOD, not resident) with
 * the active zone outlined in the accent colour. Double-click a cell to
 * make it active (empty cells become implicit zones, created on the first
 * edit). Click the edge between two zones to cycle its level Full -> LOD ->
 * None (both directions; Shift edits only the direction away from the
 * active zone); overridden edges are drawn in their own colour so
 * overrides are easy to audit. "Add link" makes an explicit edge from the
 * active zone to any zone in any world.
 *
 * Zone Settings: display name, overlap overrides per face, notes (kept in
 * the world file's extras), and Rebake HLOD. Name, edge and overlap edits
 * are undoable. */
#include "ed_imgui.h"
#include "ed_internal.h"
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
    if (c->symmetric) kly_project_edge_set_symmetric(c->p, c->a, c->b, (KlyEdgeLevel)c->after);
    else kly_project_edge_set(c->p, c->a, c->b, (KlyEdgeLevel)c->after);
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

/* Draws the marker on the edge between cells and handles a click on it. */
static void edge_marker(KlyEditor *ed, ImDrawList *dl, ImVec2 p0, ImVec2 p1, KlyZoneKey a, KlyZoneKey b, ImVec2 mouse,
                        bool clicked, bool *consumed) {
    uint8_t lvl = 0;
    bool authored = edge_authored(ed->project, a, b, &lvl);
    ImU32 col = authored ? tc(ed, ED_COL_EDGE_OVERRIDE)
                : lvl == KLY_EDGE_FULL ? tc(ed, ED_COL_TIER_FULL) : tc(ed, ED_COL_TIER_LOD);
    float thick = authored ? 4.0f : 2.0f;
    ImVec2 m = ed_v2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
    ImVec2 q0 = ed_v2(m.x + (p0.x - m.x) * 0.6f, m.y + (p0.y - m.y) * 0.6f);
    ImVec2 q1 = ed_v2(m.x + (p1.x - m.x) * 0.6f, m.y + (p1.y - m.y) * 0.6f);
    if (lvl == KLY_EDGE_NONE) {
        /* dashed: cut off */
        ImDrawList_AddLine(dl, q0, ed_v2((q0.x + m.x) / 2, (q0.y + m.y) / 2), col, thick);
        ImDrawList_AddLine(dl, ed_v2((q1.x + m.x) / 2, (q1.y + m.y) / 2), q1, col, thick);
    } else {
        ImDrawList_AddLine(dl, q0, q1, col, thick);
        if (lvl == KLY_EDGE_LOD) ImDrawList_AddCircle(dl, m, 3.0f, col, 8, 1.5f);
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
        snprintf(ed->tooltip, sizeof ed->tooltip, "Edge %s%s: click to cycle Full > LOD > None (Shift: one direction)",
                 names[lvl], authored ? " (override)" : "");
        igSetTooltip("%s", ed->tooltip);
    }
}

static int g_link_world;

static void link_picker(KlyEditor *ed) {
    if (!igBeginPopup("add_link", 0)) return;
    kui_heading(KUI_ICON_LINK "  Link to zone");
    for (uint32_t wi = 0; wi < kly_project_world_count(ed->project); wi++) {
        KlyWorld *w = kly_project_world_at(ed->project, wi);
        for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
            KlyZoneKey z = kly_world_zone_at(w, i);
            if (z == ed->zones.active) continue;
            char fq[KLY_ZONE_FQID_MAX], label[200];
            kly_world_zone_fqid(w, z, fq, sizeof fq);
            const char *dn = kly_world_zone_display_name(w, z);
            snprintf(label, sizeof label, "%s%s%s##l%llx", fq, dn && dn[0] ? "  " : "", dn ? dn : "", (unsigned long long)z);
            if (igSelectable_Bool(label, false, 0, ed_v2(0, 0))) ed_set_edge(ed, ed->zones.active, z, KLY_EDGE_FULL, false);
            ed_kui_anchor(fq);
        }
    }
    igEndPopup();
    (void)g_link_world;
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
    if (kui_button(KUI_ICON_LINK " Add link")) igOpenPopup_Str("add_link", 0);
    link_picker(ed);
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
#define CELL_MIN(x, z) ed_v2(centre.x + ((float)((x) - ax) - 0.5f) * cs, centre.y + ((float)((z) - az) - 0.5f) * cs)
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
            if (dbl && mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y)
                kly_editor_set_active_zone(ed, kly_world_key(w), kly_iv3(x, ay, z));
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
            if (r && r != zk) edge_marker(ed, dl, ed_v2(b.x, a.y), b, zk, r, mouse, clicked, &consumed);
            if (d && d != zk) edge_marker(ed, dl, ed_v2(a.x, b.y), b, zk, d, mouse, clicked, &consumed);
        }
    }
#undef CELL_MIN
    ImDrawList_PopClipRect(dl);
    /* Legend and explicit links of the active zone. */
    ImU32 lc[4] = { tc(ed, ED_COL_ACCENT), tc(ed, ED_COL_TIER_FULL), tc(ed, ED_COL_TIER_LOD), tc(ed, ED_COL_EDGE_OVERRIDE) };
    const char *ln[4] = { "Active", "Full", "LOD", "Override" };
    for (int i = 0; i < 4; i++) {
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
            char fq[KLY_ZONE_FQID_MAX];
            kly_world_zone_fqid(e->to_world, e->to, fq, sizeof fq);
            kui_text(KUI_ICON_LINK " %s  (%s)", fq, e->level == KLY_EDGE_FULL ? "Full" : "LOD");
            igSameLine(0, 8);
            igPushID_Str(fq);
            if (igSmallButton(KUI_ICON_TRASH)) {
                kly_project_edge_clear(ed->project, ed->zones.active, e->to);
                ed_zones_refresh(ed);
                igPopID();
                break;
            }
            igPopID();
        }
        kly_vec_free(&v);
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

static void set_notes(KlyWorld *w, const char *id, const char *text) {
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
        uint32_t nc = 0;
        kly_world_zone_cells(w, z, &nc);
        kui_prop_readonly("Cells", "%u", nc);
        static const char *faces[6] = { "Overlap -X", "Overlap +X", "Overlap -Y", "Overlap +Y", "Overlap -Z", "Overlap +Z" };
        for (uint32_t f = 0; f < 6; f++) {
            double v = kly_world_zone_overlap(w, z, (KlyFace)f);
            double before = v;
            if (kui_prop_float(faces[f], &v, 0.25, 0.0, 64.0, "m") && v != before) {
                OverlapCmd *c = KLY_NEW(OverlapCmd);
                *c = (OverlapCmd){ w, z, f, (float)before, (float)v };
                overlap_redo(c);
                kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Overlap", .redo = overlap_redo,
                                                               .undo = overlap_undo, .free = kly_free, .data = c });
                ed_zones_mark_dirty(ed, z);
            }
        }
        kui_prop_label("Notes", NULL);
        if (igInputTextMultiline("##notes", notes, sizeof notes, ed_v2(-FLT_MIN, igGetTextLineHeight() * 4), 0, NULL, NULL))
            set_notes(w, id, notes);
        ed_kui_anchor("Notes");
        kui_props_end();
    }
    EdResident *r = ed_zones_find(ed, z);
    if (kui_button(KUI_ICON_CUBES " Rebake HLOD")) ed_zones_rebake(ed, z);
    igSameLine(0, -1);
    if (r && r->hlod_stale) kui_text_accent(KUI_ICON_WARNING " HLOD stale (queued)");
    else if (r) kui_text_dim("HLOD: %u triangles, error %.3f m", r->hlod_triangles, (double)r->hlod_error);
    if (r && r->dirty) kui_text_dim(KUI_ICON_SAVE " Unsaved changes");
}
