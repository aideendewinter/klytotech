/* Klytotech editor — fields that hold places (kly/editor_links.h).
 *
 * KLY_POINT / KLY_POINT_IN vector fields get a "pick position" button in
 * the Inspector: armed, the next viewport click sets the field to the
 * point under the mouse. A KLY_POINT_IN field's point belongs to the zone
 * its zone field names, so the pick makes that zone active (the camera at
 * its centre, looking down), and the click there ends it: the editor comes
 * back to the entity's zone and camera, then sets the field (one undo
 * step; the entity is found again by GUID, as its zone may have reloaded).
 *
 * KLY_HALF_EXTENTS vector fields draw their box around the selected
 * entity (its position and rotation) with a handle on each face; dragging
 * a handle moves that face and the opposite one (the box stays centred on
 * the entity), one undo step per drag. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_links.h"
#include "kly/editor_undo.h"
#include "kly/physics.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

struct EdFields {
    /* point pick */
    bool armed;
    uint64_t entity_guid;
    char comp[64], field[64];
    bool away;                 /* switched to the point's zone */
    char home_world[64];
    KlyIVec3 home_anchor;
    EdCamera home_cam;
    /* box handle drag */
    bool dragging;
    KlyEntity drag_e;
    KlyId drag_comp;
    uint32_t drag_field;       /* field index in the component's type */
    uint32_t drag_face;
    float drag_s0;             /* axis parameter at the press */
    float drag_h0;             /* the half extent at the press (scaled) */
    float drag_scale;          /* the entity's scale along the dragged axis */
};

static EdFields *state(KlyEditor *ed) {
    if (!ed->fields) ed->fields = KLY_NEW(EdFields);
    return ed->fields;
}

void ed_fields_free(KlyEditor *ed) {
    kly_free(ed->fields);
    ed->fields = NULL;
}

static const KlyFieldDesc *field_of(KlyEditor *ed, KlyId comp, const char *name, uint32_t *index) {
    const KlyTypeDesc *t = kly_component_type(ed->ecs, comp);
    for (uint32_t i = 0; t && i < t->field_count; i++)
        if (!strcmp(t->fields[i].name, name)) {
            if (index) *index = i;
            return &t->fields[i];
        }
    return NULL;
}

/* ---- point picks ---- */

bool kly_editor_picking_point(const KlyEditor *ed) { return ed->fields && ed->fields->armed; }
bool ed_fields_picking(const KlyEditor *ed) { return kly_editor_picking_point(ed); }

static void go_home(KlyEditor *ed, EdFields *s) {
    if (!s->away) return;
    s->away = false;
    kly_editor_set_active_zone(ed, s->home_world, s->home_anchor);
    ed->vp.cam = s->home_cam;
}

void kly_editor_pick_point_cancel(KlyEditor *ed) {
    EdFields *s = ed->fields;
    if (!s || !s->armed) return;
    go_home(ed, s);
    s->armed = false;
    KlyEntity e = kly_entity_by_guid(ed->ecs, s->entity_guid);
    if (e) ed->selected = e;
}

bool kly_editor_pick_point_begin(KlyEditor *ed, const char *component, const char *field) {
    if (!ed->project || !ed->selected || !kly_entity_alive(ed->ecs, ed->selected)) return false;
    KlyId cid = kly_component_lookup(ed->ecs, component);
    const KlyFieldDesc *f = cid ? field_of(ed, cid, field, NULL) : NULL;
    if (!f || f->type != KLY_TYPE_VEC3 || !kly_get_id(ed->ecs, ed->selected, cid)) {
        ed_toast(ed, "%s.%s isn't a position of the selection", component, field);
        return false;
    }
    EdFields *s = state(ed);
    if (s->armed) kly_editor_pick_point_cancel(ed);
    memset(s, 0, sizeof *s);
    s->armed = true;
    s->entity_guid = kly_entity_guid(ed->ecs, ed->selected);
    snprintf(s->comp, sizeof s->comp, "%s", component);
    snprintf(s->field, sizeof s->field, "%s", field);
    /* the zone the point belongs to */
    KlyZoneKey target = 0;
    if (f->point_zone) {
        const KlyFieldDesc *zf = field_of(ed, cid, f->point_zone, NULL);
        const uint8_t *base = kly_get_id(ed->ecs, ed->selected, cid);
        if (zf && kly_prim_size(zf->type) == 8) memcpy(&target, base + zf->offset, 8);
    }
    if (target && target != ed->zones.active) {
        KlyWorld *w = NULL;
        if (!kly_project_zone_resolve(ed->project, target, &w) || !w) {
            ed_toast(ed, "%s names no zone of the project: pick its zone first", f->point_zone);
            s->armed = false;
            return false;
        }
        snprintf(s->home_world, sizeof s->home_world, "%s", kly_world_key(ed->zones.world));
        s->home_anchor = ed->zones.anchor;
        s->home_cam = ed->vp.cam;
        s->away = true;
        KlyIVec3 a = kly_world_zone_anchor(w, target);
        kly_editor_set_active_zone(ed, kly_world_key(w), a);
        /* over the zone's centre, looking down at it */
        KlyAabb core = kly_world_zone_bounds(w, target, KLY_REGION_CORE);
        KlyVec3 c = kly_v3_scale(kly_v3_add(core.min, core.max), 0.5f);
        float span = KLY_MAX(core.max.x - core.min.x, core.max.z - core.min.z);
        ed->vp.cam.pos = kly_v3(c.x, core.min.y + span * 0.6f, c.z + span * 0.45f);
        ed->vp.cam.yaw = 0.0f;
        ed->vp.cam.pitch = -0.9f;
    }
    return true;
}

bool kly_editor_pick_point_at(KlyEditor *ed, KlyVec3 local_pos) {
    EdFields *s = ed->fields;
    if (!s || !s->armed) return false;
    go_home(ed, s);
    s->armed = false;
    KlyEntity e = kly_entity_by_guid(ed->ecs, s->entity_guid);
    KlyId cid = kly_component_lookup(ed->ecs, s->comp);
    if (!e || !cid) {
        ed_toast(ed, "The entity of the pick is gone");
        return false;
    }
    ed->selected = e;
    if (!kly_undo_set_field(ed->undo, e, cid, s->field, &local_pos)) return false;
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    ed_toast(ed, KUI_ICON_CROSSHAIRS " %s = %.2f, %.2f, %.2f", s->field, local_pos.x, local_pos.y, local_pos.z);
    return true;
}

void ed_fields_pick_click(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd) {
    kly_editor_pick_point_at(ed, ed_surface_point(ed, ro, rd));
}

void ed_fields_point_button(KlyEditor *ed, KlyEntity e, const char *component, const char *path, const char *zone_field) {
    EdFields *s = ed->fields;
    bool armed = s && s->armed && s->entity_guid == kly_entity_guid(ed->ecs, e) && !strcmp(s->comp, component) &&
                 !strcmp(s->field, path);
    if (armed) igPushStyleColor_U32(ImGuiCol_Button, igGetColorU32_Col(ImGuiCol_ButtonActive, 1.0f));
    char label[160], an[160];
    snprintf(label, sizeof label, "%s##pickpos.%s.%s", armed ? KUI_ICON_CROSSHAIRS " Click in the viewport (Esc)"
                                                             : KUI_ICON_CROSSHAIRS " Pick position in viewport",
             component, path);
    bool click = igSmallButton(label);
    if (armed) igPopStyleColor(1);
    snprintf(an, sizeof an, "inspector.pickpos.%s.%s", component, path);
    ed_kui_anchor(an);
    if (igIsItemHovered(0))
        igSetTooltip(zone_field ? "Click the point in the viewport: the zone named by %s opens for the click"
                                : "Click the point in the viewport%s", zone_field ? zone_field : "");
    if (!click) return;
    if (armed) {
        kly_editor_pick_point_cancel(ed);
    } else {
        ed->selected = e;
        kly_editor_pick_point_begin(ed, component, path);
    }
}

/* ---- box fields ---- */

typedef struct BoxField {
    KlyEntity e;
    KlyId comp;
    uint32_t field;
    KlyVec3 he;
    KlyVec3 scale;             /* a collider follows its entity's scale; 1 for others */
    KlyVec3 center;            /* viewport space */
    KlyQuat rot;
    bool collider;             /* KlyCollider: only its box shape uses half_extents */
} BoxField;

typedef struct IdList {
    KlyId ids[64];
    uint32_t n;
} IdList;
static void push_id(KlyId id, void *u) {
    IdList *l = u;
    if (l->n < KLY_ARRAY_COUNT(l->ids)) l->ids[l->n++] = id;
}

static uint32_t box_fields(KlyEditor *ed, BoxField *out, uint32_t cap) {
    KlyEntity e = ed->selected;
    if (!e || !kly_entity_alive(ed->ecs, e) || ed_entity_zone(ed, e) != ed->zones.active) return 0;
    const KlyTransform *t = kly_get(ed->ecs, e, KlyTransform);
    if (!t) return 0;
    uint32_t n = 0;
    IdList l = { 0 };
    kly_entity_each_id(ed->ecs, e, push_id, &l);
    KlyId *ids = l.ids;
    for (uint32_t c = 0; c < l.n && n < cap; c++) {
        const KlyTypeDesc *td = kly_component_type(ed->ecs, ids[c]);
        const uint8_t *base = kly_get_id(ed->ecs, e, ids[c]);
        if (!td || !base) continue;
        for (uint32_t i = 0; i < td->field_count && n < cap; i++) {
            const KlyFieldDesc *f = &td->fields[i];
            if (!f->half_extents || f->type != KLY_TYPE_VEC3) continue;
            if (ids[c] == KLY_ID(KlyCollider) && ((const KlyCollider *)base)->type != KLY_SHAPE_BOX) continue;
            KlyVec3 he;
            memcpy(&he, base + f->offset, sizeof he);
            if (!(he.x > 0 && he.y > 0 && he.z > 0)) continue;
            bool collider = ids[c] == KLY_ID(KlyCollider);
            /* as physics scales it: absolute, at least a tiny size */
            KlyVec3 sc = collider ? kly_v3(KLY_MAX(fabsf(t->scale.x), 1e-4f), KLY_MAX(fabsf(t->scale.y), 1e-4f),
                                           KLY_MAX(fabsf(t->scale.z), 1e-4f))
                                  : kly_v3(1, 1, 1);
            out[n++] = (BoxField){ e, ids[c], i, he, sc, t->pos, t->rot, collider };
        }
    }
    return n;
}

static KlyVec3 face_axis(const BoxField *b, uint32_t face) {
    KlyVec3 a = kly_v3(face / 2 == 0 ? 1.0f : 0, face / 2 == 1 ? 1.0f : 0, face / 2 == 2 ? 1.0f : 0);
    if ((face & 1) == 0) a = kly_v3_neg(a);
    return kly_quat_rotate(b->rot, a);
}
static float he_axis(KlyVec3 he, uint32_t face) { return face / 2 == 0 ? he.x : face / 2 == 1 ? he.y : he.z; }
/* The half extent along a face's axis as it shows (scaled). */
static float shown_axis(const BoxField *b, uint32_t face) { return he_axis(b->he, face) * he_axis(b->scale, face); }
static KlyVec3 face_center(const BoxField *b, uint32_t face) {
    return kly_v3_add(b->center, kly_v3_scale(face_axis(b, face), shown_axis(b, face)));
}

void ed_fields_overlay(KlyEditor *ed, void *draw_list) {
    if (!ed->project) return;
    if (ed->fields && ed->fields->armed) {
        char text[200];
        snprintf(text, sizeof text, KUI_ICON_CROSSHAIRS "  Click the position of %s.%s (Esc cancels)", ed->fields->comp,
                 ed->fields->field);
        ImDrawList_AddText_Vec2(draw_list, ed_v2(ed->vp.x + 10, ed->vp.y + ed->vp.h - igGetTextLineHeight() - 10),
                                tc(ed, ED_COL_ACCENT_HOVER), text, NULL);
        if (igIsKeyPressed_Bool(ImGuiKey_Escape, false)) kly_editor_pick_point_cancel(ed);
    }
    BoxField bf[4];
    uint32_t n = box_fields(ed, bf, 4);
    KlyVec3 off = ed_zone_offset(ed, ed->zones.anchor);
    for (uint32_t i = 0; i < n; i++) {
        BoxField *b = &bf[i];
        b->center = kly_v3_add(b->center, off);
        ImU32 col = b->collider ? tc(ed, ED_COL_SUCCESS) : tc(ed, ED_COL_WARNING);
        KlyVec3 ax = kly_quat_rotate(b->rot, kly_v3(b->he.x * b->scale.x, 0, 0)),
                ay = kly_quat_rotate(b->rot, kly_v3(0, b->he.y * b->scale.y, 0)),
                az = kly_quat_rotate(b->rot, kly_v3(0, 0, b->he.z * b->scale.z));
        KlyVec3 cn[8];
        for (int k = 0; k < 8; k++)
            cn[k] = kly_v3_add(b->center, kly_v3_add(kly_v3_scale(ax, k & 1 ? 1.f : -1.f),
                                                     kly_v3_add(kly_v3_scale(ay, k & 2 ? 1.f : -1.f), kly_v3_scale(az, k & 4 ? 1.f : -1.f))));
        static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                          { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        for (int k = 0; k < 12; k++) ed_viewport_line(ed, draw_list, cn[edges[k][0]], cn[edges[k][1]], col, 1.5f);
        bool drag = ed->fields && ed->fields->dragging && ed->fields->drag_comp == b->comp && ed->fields->drag_field == b->field;
        for (uint32_t f = 0; f < 6; f++) {
            float sx, sy;
            if (!ed_viewport_project(ed, face_center(b, f), &sx, &sy)) continue;
            bool hot = drag && ed->fields->drag_face == f;
            ImDrawList_AddRectFilled(draw_list, ed_v2(sx - 4, sy - 4), ed_v2(sx + 4, sy + 4),
                                     hot ? tc(ed, ED_COL_ACCENT_HOVER) : col, 1, 0);
            char an[96];
            snprintf(an, sizeof an, "viewport.extent.%u.%u", i, f);
            ed_kui_anchor_rect(an, sx - 4, sy - 4, 8, 8);
        }
    }
}

/* Parameter along the line p + s*a closest to the ray ro + t*rd. */
static float axis_param(KlyVec3 p, KlyVec3 a, KlyVec3 ro, KlyVec3 rd) {
    KlyVec3 w = kly_v3_sub(p, ro);
    float b = kly_v3_dot(a, rd), d = kly_v3_dot(a, w), e = kly_v3_dot(rd, w);
    float den = 1.0f - b * b;
    if (fabsf(den) < 1e-5f) return 0.0f;
    return (b * e - d) / den;
}

static void set_extent(KlyEditor *ed, EdFields *s, float h) {
    uint8_t *base = kly_get_mut_id(ed->ecs, s->drag_e, s->drag_comp);
    const KlyTypeDesc *td = kly_component_type(ed->ecs, s->drag_comp);
    if (!base || !td) return;
    float *v = (float *)(base + td->fields[s->drag_field].offset);
    v[s->drag_face / 2] = KLY_MAX(h / s->drag_scale, 0.01f);
}

static bool drag_begin(KlyEditor *ed, const BoxField *b, uint32_t face, KlyVec3 ro, KlyVec3 rd) {
    EdFields *s = state(ed);
    if (!kly_undo_capture(ed->undo, b->e, b->comp)) return false;
    s->dragging = true;
    s->drag_e = b->e;
    s->drag_comp = b->comp;
    s->drag_field = b->field;
    s->drag_face = face;
    s->drag_h0 = shown_axis(b, face);
    s->drag_scale = he_axis(b->scale, face);
    s->drag_s0 = axis_param(b->center, face_axis(b, face), ro, rd);
    return true;
}

static void drag_end(KlyEditor *ed) {
    EdFields *s = ed->fields;
    s->dragging = false;
    const KlyTypeDesc *td = kly_component_type(ed->ecs, s->drag_comp);
    char label[96];
    snprintf(label, sizeof label, "Resize %s", td ? td->fields[s->drag_field].name : "box");
    if (kly_undo_commit(ed->undo, s->drag_e, s->drag_comp, label)) ed_zones_mark_dirty(ed, ed_entity_zone(ed, s->drag_e));
}

bool ed_fields_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my, bool pressed, bool down) {
    EdFields *s = ed->fields;
    BoxField bf[4];
    uint32_t n = box_fields(ed, bf, 4);
    KlyVec3 off = ed_zone_offset(ed, ed->zones.anchor);
    for (uint32_t i = 0; i < n; i++) bf[i].center = kly_v3_add(bf[i].center, off);
    if (s && s->dragging) {
        const BoxField *b = NULL;
        for (uint32_t i = 0; i < n; i++) if (bf[i].comp == s->drag_comp && bf[i].field == s->drag_field) b = &bf[i];
        if (!down || !b) {
            drag_end(ed);
            return true;
        }
        float sp = axis_param(b->center, face_axis(b, s->drag_face), ro, rd);
        set_extent(ed, s, s->drag_h0 + (sp - s->drag_s0));
        return true;
    }
    if (!pressed) return false;
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t f = 0; f < 6; f++) {
            float sx, sy;
            if (!ed_viewport_project(ed, face_center(&bf[i], f), &sx, &sy)) continue;
            if (fabsf(sx - mx) <= 6 && fabsf(sy - my) <= 6) return drag_begin(ed, &bf[i], f, ro, rd);
        }
    return false;
}

bool kly_editor_drag_extent(KlyEditor *ed, const char *component, const char *field, uint32_t face, float distance) {
    if (!ed->project || face > 5) return false;
    KlyId cid = kly_component_lookup(ed->ecs, component);
    uint32_t fi = 0;
    if (!cid || !field_of(ed, cid, field, &fi)) return false;
    BoxField bf[4];
    uint32_t n = box_fields(ed, bf, 4);
    BoxField *b = NULL;
    for (uint32_t i = 0; i < n; i++) if (bf[i].comp == cid && bf[i].field == fi) b = &bf[i];
    if (!b) return false;
    b->center = kly_v3_add(b->center, ed_zone_offset(ed, ed->zones.anchor));
    /* through the mouse path: a ray at the face's handle, then one at the
     * handle moved along the face's axis */
    KlyVec3 a = face_axis(b, face), p0 = face_center(b, face);
    KlyVec3 side = kly_v3_norm(kly_v3_cross(a, fabsf(a.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0)));
    KlyVec3 ro = kly_v3_add(p0, kly_v3_scale(side, 6.0f));
    if (!drag_begin(ed, b, face, ro, kly_v3_norm(kly_v3_sub(p0, ro)))) return false;
    KlyVec3 p1 = kly_v3_add(p0, kly_v3_scale(a, distance));
    ed_fields_viewport_input(ed, ro, kly_v3_norm(kly_v3_sub(p1, ro)), 0, 0, false, true);
    ed_fields_viewport_input(ed, ro, kly_v3_norm(kly_v3_sub(p1, ro)), 0, 0, false, false);
    return true;
}
