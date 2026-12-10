/* Klytotech editor — outliner: the active zone's entities as a ChildOf
 * hierarchy. Other loaded zones' entities are listed below, locked.
 *
 * Search filters the active zone's entities by name (a flat list of the
 * matches). Double-click a row (or Rename in its context menu) to rename
 * it in place; drag a row onto the middle of another to make it that
 * one's child (after its other children), onto a row's top or bottom
 * edge to put it before or after that row among its siblings, or onto
 * "Drop here for the top level" to unparent it. Reparenting keeps where
 * the entity is in the world; each is one undo step. Children are listed
 * in their sibling order (KlySibling), the top level by GUID. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/anim_mesh.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/world.h"

#include <float.h>
#include <stdio.h>
#include <string.h>

static struct {
    char search[64];
    KlyEntity renaming;        /* the row being renamed in place, 0 = none */
    KlyEntity scrolled_to;     /* the selection the list last scrolled to */
    bool rename_focus;
    char name[128];
} g_out;

typedef struct Node {
    KlyEntity e;
    uint32_t parent_index; /* entity index of parent, 0 = root */
    uint64_t order, guid;  /* sibling order (none: last), then GUID */
} Node;

static bool node_before(const Node *a, const Node *b) {
    if (a->order != b->order) return a->order < b->order;
    return a->guid < b->guid;
}

typedef struct Tree {
    KlyVec(Node) nodes;
} Tree;

static void collect(KlyEditor *ed, KlyEntity zent, Tree *t) {
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(InZone), zent), KLY_ACCESS_NONE } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            KlyEntity p = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
            const KlySibling *sb = kly_get(ed->ecs, e, KlySibling);
            kly_vec_push(&t->nodes, ((Node){ e, p ? kly_entity_index(p) : 0, sb ? sb->order : UINT64_MAX, kly_entity_guid(ed->ecs, e) }));
        }
    }
    kly_query_free(ed->ecs, q);
    /* Siblings in their order (the same every run); the top level by GUID */
    for (uint32_t i = 1; i < t->nodes.len; i++)
        for (uint32_t k = i; k > 0 && node_before(&t->nodes.data[k], &t->nodes.data[k - 1]); k--) {
            Node x = t->nodes.data[k];
            t->nodes.data[k] = t->nodes.data[k - 1];
            t->nodes.data[k - 1] = x;
        }
}

static bool in_tree(const Tree *t, uint32_t index) {
    kly_vec_foreach(Node, n, &t->nodes) if (kly_entity_index(n->e) == index) return true;
    return false;
}

static bool has_children(const Tree *t, KlyEntity e) {
    kly_vec_foreach(Node, n, &t->nodes) if (n->parent_index == kly_entity_index(e)) return true;
    return false;
}

static void label_of(KlyEditor *ed, KlyEntity e, char *buf, size_t cap) {
    const char *nm = kly_entity_name(ed->ecs, e);
    const char *icon = KUI_ICON_CUBE;
    if (nm && nm[0]) snprintf(buf, cap, "%s  %s##e%llu", icon, nm, (unsigned long long)e);
    else snprintf(buf, cap, "%s  Entity %u##e%llu", icon, kly_entity_index(e), (unsigned long long)e);
}

static bool name_matches(const char *name, const char *search) {
    if (!search[0]) return true;
    for (const char *h = name; *h; h++) {
        const char *a = h, *b = search;
        while (*a && *b && ((*a | 32) == (*b | 32))) a++, b++;
        if (!*b) return true;
    }
    return false;
}

/* The entity's transform in its zone (its parents' applied). */
static KlyMat4 zone_matrix(KlyEcs *ecs, KlyEntity e) {
    KlyMat4 m = kly_mat4_identity();
    for (int d = 0; e && d < 32; d++) {
        const KlyTransform *t = kly_get(ecs, e, KlyTransform);
        if (t) m = kly_mat4_mul(kly_transform_matrix(*t), m);
        e = kly_target(ecs, e, KLY_ID(ChildOf), 0);
    }
    return m;
}

/* e's sibling order, as part of the open undo step */
static void set_order(KlyEditor *ed, KlyEntity e, uint32_t order) {
    const KlySibling *sb = kly_get(ed->ecs, e, KlySibling);
    if (!sb) kly_undo_add_component(ed->undo, e, KLY_ID(KlySibling), &(KlySibling){ order });
    else if (sb->order != order) kly_undo_set_field(ed->undo, e, KLY_ID(KlySibling), "order", &order);
}

bool kly_editor_reparent(KlyEditor *ed, KlyEntity e, KlyEntity parent) {
    KlyEcs *ecs = ed->ecs;
    if (!ed->undo || !e || !kly_entity_alive(ecs, e) || (parent && !kly_entity_alive(ecs, parent))) return false;
    KlyZoneKey z = ed_entity_zone(ed, e);
    if (z != ed->zones.active || (parent && ed_entity_zone(ed, parent) != z)) return false; /* the active zone only */
    for (KlyEntity p = parent; p; p = kly_target(ecs, p, KLY_ID(ChildOf), 0))
        if (p == e) return false; /* not under itself or its own children */
    KlyEntity old = kly_target(ecs, e, KLY_ID(ChildOf), 0);
    if (old == parent) return true;
    /* where it is stays where it is: its new local transform */
    KlyMat4 world = zone_matrix(ecs, e);
    KlyMat4 pm = parent ? zone_matrix(ecs, parent) : kly_mat4_identity();
    kly_undo_begin(ed->undo, parent ? "Reparent" : "Unparent");
    if (kly_has(ecs, e, KlyTransform)) {
        KlyTransform local = kly_transform_from_mat4(kly_mat4_mul(kly_mat4_inverse(pm), world));
        kly_undo_set_field(ed->undo, e, KLY_ID(KlyTransform), "pos", &local.pos);
        kly_undo_set_field(ed->undo, e, KLY_ID(KlyTransform), "rot", &local.rot);
        kly_undo_set_field(ed->undo, e, KLY_ID(KlyTransform), "scale", &local.scale);
    }
    if (old) kly_undo_remove_component(ed->undo, e, kly_pair(KLY_ID(ChildOf), old));
    if (parent) {
        kly_undo_add_component(ed->undo, e, kly_pair(KLY_ID(ChildOf), parent), NULL);
        /* after the new parent's other children */
        uint32_t n = kly_children_of(ecs, parent, NULL, 0), next = 0;
        KlyEntity *kids = kly_calloc(n ? n : 1, sizeof(KlyEntity));
        kly_children_of(ecs, parent, kids, n);
        for (uint32_t i = 0; i < n; i++) {
            const KlySibling *sb = kids[i] != e ? kly_get(ecs, kids[i], KlySibling) : NULL;
            if (sb && sb->order + 1 > next) next = sb->order + 1;
        }
        kly_free(kids);
        set_order(ed, e, next);
    } else if (kly_has(ecs, e, KlySibling)) {
        kly_undo_remove_component(ed->undo, e, KLY_ID(KlySibling));
    }
    kly_undo_end(ed->undo);
    ed_zones_mark_dirty(ed, z);
    return true;
}

bool kly_editor_reorder(KlyEditor *ed, KlyEntity e, KlyEntity sibling, bool after) {
    KlyEcs *ecs = ed->ecs;
    if (!ed->undo || !e || !sibling || e == sibling || !kly_entity_alive(ecs, e) || !kly_entity_alive(ecs, sibling)) return false;
    KlyEntity parent = kly_target(ecs, sibling, KLY_ID(ChildOf), 0);
    KlyZoneKey z = ed_entity_zone(ed, e);
    if (z != ed->zones.active || ed_entity_zone(ed, sibling) != z) return false;
    for (KlyEntity p = parent; p; p = kly_target(ecs, p, KLY_ID(ChildOf), 0))
        if (p == e) return false;
    kly_undo_begin(ed->undo, "Reorder");
    if (kly_target(ecs, e, KLY_ID(ChildOf), 0) != parent && !kly_editor_reparent(ed, e, parent)) {
        kly_undo_end(ed->undo);
        return false;
    }
    if (parent) {
        /* the siblings renumbered 0, 1, ... with e beside `sibling` */
        uint32_t n = kly_children_of(ecs, parent, NULL, 0), at = 0;
        KlyEntity *kids = kly_calloc(n ? n : 1, sizeof(KlyEntity));
        kly_children_of(ecs, parent, kids, n);
        for (uint32_t i = 0; i < n; i++) {
            if (kids[i] == e) continue;
            if (kids[i] == sibling && !after) set_order(ed, e, at++);
            set_order(ed, kids[i], at++);
            if (kids[i] == sibling && after) set_order(ed, e, at++);
        }
        kly_free(kids);
    }
    kly_undo_end(ed->undo);
    ed_zones_mark_dirty(ed, z);
    return true;
}

/* A row as a drag source (its entity) and a drop target (make it the parent). */
static void drag_drop(KlyEditor *ed, KlyEntity e) {
    if (igBeginDragDropSource(0)) {
        igSetDragDropPayload("KLY_OUTLINER_ENTITY", &e, sizeof e, 0);
        const char *nm = kly_entity_name(ed->ecs, e);
        igText("%s  %s", KUI_ICON_CUBE, nm && nm[0] ? nm : "Entity");
        igEndDragDropSource();
    }
    if (igBeginDragDropTarget()) {
        const ImGuiPayload *pl = igAcceptDragDropPayload("KLY_OUTLINER_ENTITY", 0);
        if (pl && pl->DataSize == sizeof(KlyEntity)) {
            KlyEntity dragged;
            memcpy(&dragged, pl->Data, sizeof dragged);
            /* the row's top or bottom edge: beside it (reorder); its middle: under it */
            ImVec2 a = igGetItemRectMin(), b = igGetItemRectMax(), m = igGetMousePos();
            float edge = (b.y - a.y) * 0.25f;
            bool ok = m.y < a.y + edge   ? kly_editor_reorder(ed, dragged, e, false)
                      : m.y > b.y - edge ? kly_editor_reorder(ed, dragged, e, true)
                                         : kly_editor_reparent(ed, dragged, e);
            if (!ok) ed_toast(ed, "An entity can't go under itself or its own children");
        }
        igEndDragDropTarget();
    }
}

static void rename_row(KlyEditor *ed, KlyEntity e) {
    if (g_out.rename_focus) igSetKeyboardFocusHere(0);
    g_out.rename_focus = false;
    igSetNextItemWidth(-FLT_MIN);
    bool enter = igInputText("##rename", g_out.name, sizeof g_out.name,
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll, NULL, NULL);
    ed_kui_anchor("outliner.rename");
    bool done = enter || igIsItemDeactivated();
    if (igIsKeyPressed_Bool(ImGuiKey_Escape, false)) {
        g_out.renaming = 0; /* cancelled */
        return;
    }
    if (!done) return;
    kly_editor_rename_entity(ed, e, g_out.name);
    g_out.renaming = 0;
}

bool kly_editor_rename_entity(KlyEditor *ed, KlyEntity e, const char *name) {
    if (!ed->undo || !e || !kly_entity_alive(ed->ecs, e) || !name) return false;
    const char *old = kly_entity_name(ed->ecs, e);
    if (old && strcmp(old, name) == 0) return true;
    if (!kly_has(ed->ecs, e, KlyName)) kly_entity_set_name(ed->ecs, e, "");
    if (!kly_undo_capturing(ed->undo, e, KLY_ID(KlyName))) kly_undo_capture(ed->undo, e, KLY_ID(KlyName));
    kly_entity_set_name(ed->ecs, e, name);
    kly_undo_commit(ed->undo, e, KLY_ID(KlyName), "Rename");
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    return true;
}

static void start_rename(KlyEditor *ed, KlyEntity e) {
    const char *nm = kly_entity_name(ed->ecs, e);
    snprintf(g_out.name, sizeof g_out.name, "%s", nm ? nm : "");
    g_out.renaming = e;
    g_out.rename_focus = true;
    ed->selected = e;
}

static void draw_node(KlyEditor *ed, const Tree *t, KlyEntity e, bool locked, int depth) {
    if (!locked && g_out.renaming == e) {
        rename_row(ed, e);
        return;
    }
    char label[160];
    label_of(ed, e, label, sizeof label);
    bool leaf = !has_children(t, e);
    bool clicked = false;
    if (locked) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
    bool open = kui_tree_node(label, leaf, ed->selected == e, &clicked);
    const char *nm = kly_entity_name(ed->ecs, e);
    if (nm) {
        ed_kui_anchor(nm);
        char an[160];
        snprintf(an, sizeof an, "outliner.%s", nm); /* the row's own (the Inspector shows the name too) */
        ed_kui_anchor(an);
    }
    if (!locked && ed->selected == e && g_out.scrolled_to != e) {
        /* a selection made elsewhere (the viewport): its row comes into view
         * (asked again until its middle is in the window: the last row can
         * reach into the bottom padding, and asking forever would fight the
         * mouse wheel) */
        ImVec2 a = igGetItemRectMin(), b = igGetItemRectMax(), wp = igGetWindowPos(), ws = igGetWindowSize();
        float mid = (a.y + b.y) * 0.5f;
        if (mid >= wp.y && mid <= wp.y + ws.y) g_out.scrolled_to = e;
        else igSetScrollHereY(0.5f);
    }
    if (!locked) {
        bool rename = igIsItemHovered(0) && igIsMouseDoubleClicked_Nil(0);
        drag_drop(ed, e);
        if (rename) start_rename(ed, e);
    } else if (igBeginDragDropTarget()) {
        /* another zone's entity: refused, and why */
        if (igAcceptDragDropPayload("KLY_OUTLINER_ENTITY", 0)) {
            char id[KLY_ZONE_ID_MAX];
            kly_zone_id_format(kly_world_zone_anchor(ed->zones.world, ed_entity_zone(ed, e)), id, sizeof id);
            ed_toast(ed, "\"%s\" is in zone %s: a parent must be in its child's zone (each zone is saved and streamed on its own)",
                     nm && nm[0] ? nm : "Entity", id);
        }
        igEndDragDropTarget();
    }
    if (locked) {
        igPopStyleColor(1);
        igSameLine(0, 6);
        igTextDisabled(KUI_ICON_LOCK);
    }
    if (clicked && ed_ref_picking_entity(ed)) {
        ed_ref_pick_entity(ed, e); /* an Inspector reference pick */
    } else if (clicked && ed_portal_link_picking(ed)) {
        ed_portal_link_pick(ed, e); /* the link tool: any zone's portal */
    } else if (clicked) {
        if (locked) {
            KlyZoneKey z = ed_entity_zone(ed, e);
            char id[KLY_ZONE_ID_MAX];
            kly_zone_id_format(kly_world_zone_anchor(ed->zones.world, z), id, sizeof id);
            snprintf(ed->message, sizeof ed->message,
                     KUI_ICON_LOCK "  \"%s\" belongs to zone %s.\nEntities from other zones are locked.", nm ? nm : "Entity", id);
            ed->vp.locked_click = e;
            ed->vp.locked_zone = z;
        } else {
            ed->selected = e;
        }
    }
    if (!locked && igBeginPopupContextItem(NULL, ImGuiPopupFlags_MouseButtonRight)) {
        if (igMenuItem_Bool(KUI_ICON_PLUS "  Create child", NULL, false, true)) {
            /* the entity and its parent link: one undo step */
            KlyZoneKey z = ed->zones.active;
            kly_undo_begin(ed->undo, "Create child");
            KlyEntity c = kly_editor_create_entity(ed, "Child", kly_v3(0, 1, 0));
            if (c) kly_undo_add_component(ed->undo, c, kly_pair(KLY_ID(ChildOf), e), NULL);
            kly_undo_end(ed->undo);
            if (c) ed_zones_mark_dirty(ed, z);
        }
        ed_kui_anchor("outliner.create_child");
        if (igMenuItem_Bool(KUI_ICON_PEN "  Rename", "F2", false, true)) start_rename(ed, e);
        ed_kui_anchor("outliner.rename_item");
        if (kly_target(ed->ecs, e, KLY_ID(ChildOf), 0)) {
            if (igMenuItem_Bool(KUI_ICON_LAYERS "  Move to Top Level", NULL, false, true)) kly_editor_reparent(ed, e, 0);
            ed_kui_anchor("outliner.unparent");
        }
        if (igMenuItem_Bool(KUI_ICON_CUBES "  Create Prefab...", NULL, false, true)) ed_prefab_create_dialog(ed, e);
        ed_kui_anchor("outliner.create_prefab");
        if (igMenuItem_Bool(KUI_ICON_TRASH "  Delete", NULL, false, true)) {
            ed->selected = e;
            kly_editor_run_command(ed, "edit.delete");
        }
        ed_kui_anchor("outliner.delete_item");
        igEndPopup();
    }
    if (open) {
        if (depth < 32)
            kly_vec_foreach(Node, n, &t->nodes) if (n->parent_index == kly_entity_index(e)) draw_node(ed, t, n->e, locked, depth + 1);
        kui_tree_pop();
    }
}

static void draw_tree(KlyEditor *ed, const Tree *t, bool locked) {
    kly_vec_foreach(Node, n, &t->nodes) {
        if (n->parent_index && in_tree(t, n->parent_index)) continue;
        draw_node(ed, t, n->e, locked, 0);
        if (!kly_entity_alive(ed->ecs, n->e)) break; /* deleted from a context menu */
    }
}

void ed_outliner_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project || !ed->zones.world) return;
    if (kui_button(KUI_ICON_PLUS " Entity")) kly_editor_run_command(ed, "edit.create_entity");
    ed_kui_anchor("outliner.add_entity");
    igSameLine(0, -1);
    /* Add Shape: the Edit > Shape commands */
    if (kui_button(KUI_ICON_PLUS " Shape")) igOpenPopup_Str("outliner_shapes", 0);
    ed_kui_anchor("outliner.add_shape");
    if (igBeginPopup("outliner_shapes", 0)) {
        static const char *const cmds[] = { "shape.cube", "shape.sphere", "shape.cylinder", "shape.capsule", "shape.plane", "shape.ramp" };
        static const char *const labels[] = { "Cube", "Sphere", "Cylinder", "Capsule", "Plane", "Ramp" };
        for (uint32_t i = 0; i < KLY_ARRAY_COUNT(cmds); i++) {
            if (igMenuItem_Bool(labels[i], NULL, false, true)) kly_editor_run_command(ed, cmds[i]);
            char an[64];
            snprintf(an, sizeof an, "outliner.shape.%s", labels[i]);
            ed_kui_anchor(an);
        }
        igEndPopup();
    }
    igSameLine(0, -1);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    kui_text_accent(KUI_ICON_CUBE " %s", id);
    igSeparator();
    if (ed->zones.implicit) {
        kui_text_dim("Empty cell: the zone is created on the first edit.");
        return;
    }
    igSetNextItemWidth(-FLT_MIN);
    igInputTextWithHint("##outliner_search", KUI_ICON_SEARCH " Search entities", g_out.search, sizeof g_out.search, 0, NULL,
                        NULL);
    ed_kui_anchor("outliner.search");
    if (g_out.renaming && !kly_entity_alive(ed->ecs, g_out.renaming)) g_out.renaming = 0;
    if (ed->selected && !g_out.renaming && igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !igIsAnyItemActive() &&
        igIsKeyPressed_Bool(ImGuiKey_F2, false) && ed_entity_zone(ed, ed->selected) == ed->zones.active)
        start_rename(ed, ed->selected);
    /* the rows scroll; the buttons and the search above stay in view */
    igBeginChild_Str("outliner_rows", ed_v2(0, 0), 0, 0);
    Tree t = { 0 };
    collect(ed, kly_world_zone_entity(ed->zones.world, ed->zones.active), &t);
    if (!t.nodes.len) kui_text_dim("No entities in this zone yet.");
    if (g_out.search[0]) {
        /* the matches, flat */
        Tree m = { 0 };
        kly_vec_foreach(Node, n, &t.nodes) {
            const char *nm = kly_entity_name(ed->ecs, n->e);
            if (nm && name_matches(nm, g_out.search)) kly_vec_push(&m.nodes, (Node){ n->e, 0 });
        }
        if (t.nodes.len && !m.nodes.len) kui_text_dim("No entity here is named like \"%s\".", g_out.search);
        draw_tree(ed, &m, false);
        kly_vec_free(&m.nodes);
    } else {
        draw_tree(ed, &t, false);
    }
    kly_vec_free(&t.nodes);
    /* Other loaded zones: visible, locked. */
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->key == ed->zones.active || !r->loaded) continue;
        KlyWorld *rw = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &rw) || !rw) continue;
        Tree o = { 0 };
        collect(ed, kly_world_zone_entity(rw, r->key), &o);
        if (o.nodes.len) {
            char zid[KLY_ZONE_ID_MAX], hdr[160];
            kly_zone_id_format(r->anchor, zid, sizeof zid);
            const char *dn = kly_world_zone_display_name(rw, r->key);
            snprintf(hdr, sizeof hdr, KUI_ICON_LOCK "  %s (%s)##other%llu", dn && dn[0] ? dn : zid, zid, (unsigned long long)r->key);
            igSetNextItemOpen(false, ImGuiCond_Once);
            bool hopen = igCollapsingHeader_TreeNodeFlags(hdr, 0);
            char an[64];
            snprintf(an, sizeof an, "outliner.zone.%s", zid);
            ed_kui_anchor(an);
            if (hopen) draw_tree(ed, &o, true);
        }
        kly_vec_free(&o.nodes);
    }
    /* while a row is dragged: the top level as a drop target, below every
     * row (above them, it would push the other zones' rows down as the
     * drag starts, from under the pointer) */
    const ImGuiPayload *pl = igGetDragDropPayload();
    if (!g_out.search[0] && pl && ImGuiPayload_IsDataType((ImGuiPayload *)pl, "KLY_OUTLINER_ENTITY")) {
        igButton(KUI_ICON_LAYERS "  Drop here for the top level", ed_v2(-FLT_MIN, 0));
        ed_kui_anchor("outliner.top_level");
        if (igBeginDragDropTarget()) {
            const ImGuiPayload *dp = igAcceptDragDropPayload("KLY_OUTLINER_ENTITY", 0);
            if (dp && dp->DataSize == sizeof(KlyEntity)) {
                KlyEntity dragged;
                memcpy(&dragged, dp->Data, sizeof dragged);
                kly_editor_reparent(ed, dragged, 0);
            }
            igEndDragDropTarget();
        }
    }
    igDummy(ed_v2(0, igGetStyle()->ItemSpacing.y)); /* the last row clear of the bottom edge */
    igEndChild();
}
