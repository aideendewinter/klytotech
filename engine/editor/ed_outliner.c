/* Klytotech editor — outliner: the active zone's entities as a ChildOf
 * hierarchy. Other loaded zones' entities are listed below, locked. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/world.h"

#include <stdio.h>

typedef struct Node {
    KlyEntity e;
    uint32_t parent_index; /* entity index of parent, 0 = root */
} Node;

typedef struct Tree {
    KlyVec(Node) nodes;
} Tree;

static void collect(KlyEditor *ed, KlyEntity zent, Tree *t) {
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(InZone), zent), KLY_ACCESS_NONE } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            KlyEntity p = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
            kly_vec_push(&t->nodes, (Node){ e, p ? kly_entity_index(p) : 0 });
        }
    }
    kly_query_free(ed->ecs, q);
    /* Stable order: by entity index. */
    for (uint32_t i = 1; i < t->nodes.len; i++)
        for (uint32_t k = i; k > 0 && kly_entity_index(t->nodes.data[k].e) < kly_entity_index(t->nodes.data[k - 1].e); k--) {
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

static void draw_node(KlyEditor *ed, const Tree *t, KlyEntity e, bool locked, int depth) {
    char label[160];
    label_of(ed, e, label, sizeof label);
    bool leaf = !has_children(t, e);
    bool clicked = false;
    if (locked) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
    bool open = kui_tree_node(label, leaf, ed->selected == e, &clicked);
    const char *nm = kly_entity_name(ed->ecs, e);
    if (nm) ed_kui_anchor(nm);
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
        if (igMenuItem_Bool(KUI_ICON_TRASH "  Delete", NULL, false, true)) {
            ed->selected = e;
            kly_editor_run_command(ed, "edit.delete");
        }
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
    igSameLine(0, -1);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    kui_text_accent(KUI_ICON_CUBE " %s", id);
    igSeparator();
    if (ed->zones.implicit) {
        kui_text_dim("Empty cell: the zone is created on the first edit.");
        return;
    }
    Tree t = { 0 };
    collect(ed, kly_world_zone_entity(ed->zones.world, ed->zones.active), &t);
    if (!t.nodes.len) kui_text_dim("No entities in this zone yet.");
    draw_tree(ed, &t, false);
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
}
