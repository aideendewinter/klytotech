/* Klytotech editor — the inspector, generated entirely from type metadata.
 *
 * Every component on the selected entity is drawn from its KlyTypeDesc:
 * the field type picks the widget (checkbox, drag, vector with axis drag
 * labels, colour, text, enum combo, flag set, nested struct, dynamic
 * array), and attributes refine it (range, units, colour, asset reference,
 * entity reference, hidden, read-only). Extensions can replace the widget
 * of a component type or of a field (kly/editor_ext.h).
 *
 * Undo. Before a component is drawn the inspector keeps a copy of it; when
 * a widget starts a gesture that copy becomes the undo capture, and when
 * the gesture finishes the stack records the delta of changed fields
 * (kly/editor_undo.h). A drag is one undo step, however many frames it
 * lasts.
 *
 * Graph nodes. When a node was selected in the Graph panel more recently
 * than an entity anywhere else, the inspector shows that node's reflected
 * props instead, with the same generated widgets: in_<pin> fields are the
 * pin's value while unconnected (read-only while a link drives it),
 * out_<pin> fields are runtime data and hidden. Edits go through the
 * graph's own undo stack (kly_graph_set_props inside kly_graph_begin/end),
 * so a drag is one graph undo step.
 *
 * Key this field. Every keyable field (numbers, booleans, enums, vectors,
 * quaternions) of an entity's component has a key icon in its label
 * column: clicking it inserts a keyframe for that field at the animation
 * time cursor on the entity's current clip (a new clip is made and
 * assigned to its player when it has none), through the animation tools'
 * undo (kly/editor_anim.h). The icon is grey when the field isn't
 * animated, green when the clip animates it and yellow when it has a key at
 * the cursor. Keying runs after the components are drawn (it may add the
 * player component, which moves the entity's storage). */
#include "ed_imgui.h"
#include "ed_internal.h"

int ed_anim_field_state(KlyEditor *ed, KlyEntity e, const char *comp, const char *field);
bool ed_anim_ref_source(KlyEditor *ed, const char *comp, const char *field, KuiPickSource *out);
bool ed_anim_key_field(KlyEditor *ed, KlyEntity e, const char *comp, const char *field);
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/graph.h"
#include "kly/world.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- assets for pickers ---- */

void ed_assets_free(KlyEditor *ed) {
    kly_vec_foreach(char *, s, &ed->asset_names) kly_free(*s);
    kly_vec_free(&ed->asset_names);
    kly_vec_free(&ed->asset_guids);
}

/* Lists <project>/assets/<file>.kmeta sidecars (GUID from their `guid`). */
static void scan_dir(KlyEditor *ed, const char *dir, const char *rel, int depth) {
    KlyPathList list = { 0 };
    if (!kly_fs_list(dir, &list)) return;
    kly_vec_foreach(char *, n, &list) {
        KlyStrBuf full = { 0 }, r = { 0 };
        kly_path_join(&full, dir, *n);
        if (rel[0]) kly_path_join(&r, rel, *n);
        else kly_sb_append_c(&r, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&full))) {
            if (depth < 6) scan_dir(ed, kly_sb_cstr(&full), kly_sb_cstr(&r), depth + 1);
        } else if (kly_str_eq_c(kly_path_extension(kly_str(*n)), "kmeta")) {
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            if (kly_kdl_parse_file(&doc, kly_sb_cstr(&full))) {
                const KlyKdlNode *g = kly_kdl_child(&doc.root, "guid");
                uint64_t guid = g ? kly_kdl_as_uint(kly_kdl_get_arg(g, 0), 0) : 0;
                if (guid) {
                    KlyStr stem = { kly_sb_cstr(&r), r.len - 6 }; /* drop ".kmeta" */
                    kly_vec_push(&ed->asset_names, kly_strndup(stem.ptr, stem.len));
                    kly_vec_push(&ed->asset_guids, guid);
                }
            }
            kly_kdl_free(&doc);
        }
        kly_sb_free(&full);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&list);
}

void ed_assets_scan(KlyEditor *ed) {
    if (ed->asset_scan_frame && ed->frame_index - ed->asset_scan_frame < 120) return;
    ed->asset_scan_frame = ed->frame_index ? ed->frame_index : 1;
    ed_assets_free(ed);
    if (!ed->project) return;
    KlyAssetDb *db = kly_editor_assets(ed);
    if (db) { /* the editor's database (ed_assets.c): current after every poll */
        for (uint32_t i = 0; i < kly_assets_count(db); i++) {
            KlyAssetInfo info;
            if (!kly_assets_at(db, i, &info)) continue;
            kly_vec_push(&ed->asset_names, kly_strdup(info.path));
            kly_vec_push(&ed->asset_guids, info.ref);
        }
        return;
    }
    KlyStrBuf d = { 0 };
    kly_path_join(&d, ed->root, "assets");
    scan_dir(ed, kly_sb_cstr(&d), "", 0);
    kly_sb_free(&d);
}

static uint32_t asset_count(void *u) { return ((KlyEditor *)u)->asset_names.len; }
static const char *asset_name(void *u, uint32_t i) { return ((KlyEditor *)u)->asset_names.data[i]; }
static uint64_t asset_id(void *u, uint32_t i) { return ((KlyEditor *)u)->asset_guids.data[i]; }

/* ---- euler helpers (degrees, yaw Y / pitch X / roll Z) ---- */

static void quat_to_euler(KlyQuat q, float out[3]) {
    float sinp = 2.0f * (q.w * q.x - q.y * q.z);
    float pitch = fabsf(sinp) >= 1.0f ? copysignf(KLY_PI / 2, sinp) : asinf(sinp);
    float yaw = atan2f(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    float roll = atan2f(2.0f * (q.w * q.z + q.x * q.y), 1.0f - 2.0f * (q.x * q.x + q.z * q.z));
    out[0] = pitch / KLY_DEG2RAD;
    out[1] = yaw / KLY_DEG2RAD;
    out[2] = roll / KLY_DEG2RAD;
}

static KlyQuat euler_to_quat(const float e[3]) {
    KlyQuat qy = kly_quat_axis_angle(kly_v3(0, 1, 0), e[1] * KLY_DEG2RAD);
    KlyQuat qx = kly_quat_axis_angle(kly_v3(1, 0, 0), e[0] * KLY_DEG2RAD);
    KlyQuat qz = kly_quat_axis_angle(kly_v3(0, 0, 1), e[2] * KLY_DEG2RAD);
    return kly_quat_norm(kly_quat_mul(qy, kly_quat_mul(qx, qz)));
}

/* ---- generated widgets ---- */

typedef struct DrawCtx {
    KlyEditor *ed;
    const KlyTypeRegistry *reg;
    const char *comp_name;
    bool started, finished, changed;
    /* graph node props: pin fields follow the in_ / out_ convention */
    const KlyGraph *graph;
    KlyGraphId node;
    /* entity components: the field path so far ("a.b.") for key icons */
    KlyEntity entity;
    char prefix[128];
} DrawCtx;

/* The field the user asked to key this frame (applied after drawing). */
static struct {
    bool pending;
    KlyEntity e;
    char comp[64], field[160];
} g_key_req;

static bool keyable(const KlyTypeRegistry *reg, const KlyFieldDesc *f) {
    if (!f || f->asset_ref || f->entity_ref || f->count > 1 || f->read_only) return false;
    switch (f->type) {
    case KLY_TYPE_BOOL: case KLY_TYPE_I8: case KLY_TYPE_U8: case KLY_TYPE_I16: case KLY_TYPE_U16:
    case KLY_TYPE_I32: case KLY_TYPE_U32: case KLY_TYPE_F32: case KLY_TYPE_F64:
    case KLY_TYPE_VEC2: case KLY_TYPE_VEC3: case KLY_TYPE_VEC4: case KLY_TYPE_QUAT: return true;
    default: {
        const KlyTypeDesc *t = kly_types_get(reg, f->type);
        return t && t->kind == KLY_KIND_ENUM;
    }
    }
}

static void gather(DrawCtx *c) {
    c->started |= kui_edit_started();
    c->finished |= kui_edit_finished();
}

static bool draw_value(DrawCtx *c, const char *label, const KlyFieldDesc *f, KlyTypeId type, void *p);

static bool draw_struct_fields(DrawCtx *c, const KlyTypeDesc *t, void *base) {
    bool changed = false;
    for (uint32_t i = 0; i < t->field_count; i++) {
        const KlyFieldDesc *f = &t->fields[i];
        if (f->hidden) continue;
        void *fp = (uint8_t *)base + f->offset;
        bool pin_driven = false;
        const char *shown = f->name;
        if (c->graph) {
            if (strncmp(f->name, "out_", 4) == 0) continue; /* runtime data */
            if (strncmp(f->name, "in_", 3) == 0) {
                shown = f->name + 3;
                pin_driven = kly_graph_input_source(c->graph, c->node, shown, NULL) != 0;
            }
        }
        if (pin_driven) {
            kui_prop_readonly(shown, KUI_ICON_LINK " connected");
            continue;
        }
        uint32_t n = f->count > 1 ? f->count : 1;
        KlyTypeId ft = f->type;
        const KlyTypeDesc *fd = kly_types_get(c->reg, ft);
        uint32_t stride = fd ? fd->size : kly_prim_size(ft);
        /* Extension field widgets (by component type and field name). */
        bool ext_changed = false;
        if (ed_ext_draw_field(c->ed, c->comp_name, f->name, fp, &ext_changed)) {
            if (ext_changed) {
                c->started = c->finished = true;
                changed = true;
            }
            continue;
        }
        if (f->read_only) igBeginDisabled(true);
        size_t plen = strlen(c->prefix);
        for (uint32_t k = 0; k < n; k++) {
            char label[96];
            if (n > 1) snprintf(label, sizeof label, "%s[%u]", shown, k);
            else snprintf(label, sizeof label, "%s", shown);
            char path[160];
            snprintf(path, sizeof path, "%s%s", c->prefix, f->name);
            bool key = c->entity && !c->graph && keyable(c->reg, f);
            if (key) {
                ed_kui_key.armed = true;
                ed_kui_key.clicked = false;
                ed_kui_key.state = ed_anim_field_state(c->ed, c->entity, c->comp_name, path);
                snprintf(ed_kui_key.anchor, sizeof ed_kui_key.anchor, "inspector.key.%s.%s", c->comp_name, path);
            }
            if (fd && fd->kind == KLY_KIND_STRUCT && n == 1) snprintf(c->prefix + plen, sizeof c->prefix - plen, "%s.", f->name);
            changed |= draw_value(c, label, f, ft, (uint8_t *)fp + (size_t)stride * k);
            c->prefix[plen] = 0;
            if (key && ed_kui_key.clicked) {
                g_key_req.pending = true;
                g_key_req.e = c->entity;
                snprintf(g_key_req.comp, sizeof g_key_req.comp, "%s", c->comp_name);
                snprintf(g_key_req.field, sizeof g_key_req.field, "%s", path);
            }
            ed_kui_key.armed = false;
        }
        if (f->read_only) igEndDisabled();
    }
    return changed;
}

static bool draw_value(DrawCtx *c, const char *label, const KlyFieldDesc *f, KlyTypeId type, void *p) {
    bool ch = false;
    const char *units = f ? f->units : NULL;
    bool ranged = f && f->has_range;
    double lo = ranged ? f->range_min : 0, hi = ranged ? f->range_max : 0;
    const KlyTypeDesc *t = kly_types_get(c->reg, type);
    switch (type) {
    case KLY_TYPE_BOOL: ch = kui_prop_bool(label, p); break;
    case KLY_TYPE_I8: case KLY_TYPE_U8: case KLY_TYPE_I16: case KLY_TYPE_U16:
    case KLY_TYPE_I32: case KLY_TYPE_U32: case KLY_TYPE_I64: case KLY_TYPE_U64: {
        if (f && f->entity_ref && kly_prim_size(type) == 8) {
            ch = kui_prop_entity(label, p, NULL);
        } else if (f && f->asset_ref && kly_prim_size(type) == 8) {
            KuiPickSource src = { asset_count, asset_name, asset_id, c->ed };
            if (!ed_anim_ref_source(c->ed, c->comp_name, f->name, &src)) ed_assets_scan(c->ed); /* clips, skeletons, meshes */
            ch = kui_prop_asset(label, p, &src);
        } else {
            int64_t v = kly_prim_get_i64(type, p);
            int64_t mn = ranged ? (int64_t)lo : 0, mx = ranged ? (int64_t)hi : 0;
            if (type == KLY_TYPE_U8) { mn = 0; mx = 255; }
            if ((ch = kui_prop_int(label, &v, mn, mx, units))) kly_prim_set_i64(type, p, v);
        }
        break;
    }
    case KLY_TYPE_F32: case KLY_TYPE_F64: {
        double v = kly_prim_get_f64(type, p);
        double speed = ranged && hi > lo ? KLY_MAX((hi - lo) / 500.0, 0.001) : 0.05;
        if ((ch = kui_prop_float(label, &v, speed, lo, hi, units))) kly_prim_set_f64(type, p, v);
        break;
    }
    case KLY_TYPE_STRING: {
        char **s = p;
        char buf[256];
        snprintf(buf, sizeof buf, "%s", *s ? *s : "");
        if ((ch = kui_prop_text(label, buf, sizeof buf))) {
            kly_free(*s);
            *s = kly_strdup(buf);
        }
        break;
    }
    case KLY_TYPE_VEC2: ch = kui_prop_vec(label, p, 2, 0.05f, (float)lo, (float)hi, units); break;
    case KLY_TYPE_VEC3:
        if (f && f->color) ch = kui_prop_color(label, p, false);
        else ch = kui_prop_vec(label, p, 3, 0.05f, (float)lo, (float)hi, units);
        break;
    case KLY_TYPE_VEC4:
        if (f && f->color) ch = kui_prop_color(label, p, true);
        else ch = kui_prop_vec(label, p, 4, 0.05f, (float)lo, (float)hi, units);
        break;
    case KLY_TYPE_QUAT: {
        float e[3];
        quat_to_euler(*(KlyQuat *)p, e);
        char l2[96];
        snprintf(l2, sizeof l2, "%s##%s", label, "euler");
        if ((ch = kui_prop_vec(l2, e, 3, 0.5f, 0, 0, "deg"))) *(KlyQuat *)p = euler_to_quat(e);
        break;
    }
    case KLY_TYPE_IVEC3: {
        kui_prop_label(label, NULL);
        char id[96];
        snprintf(id, sizeof id, "##%s", label);
        ch = igDragScalarN(id, ImGuiDataType_S32, p, 3, 0.2f, NULL, NULL, "%d", 0);
        break;
    }
    case KLY_TYPE_DVEC3: {
        kui_prop_label(label, NULL);
        char id[96];
        snprintf(id, sizeof id, "##%s", label);
        ch = igDragScalarN(id, ImGuiDataType_Double, p, 3, 0.05f, NULL, NULL, "%.3f", 0);
        break;
    }
    case KLY_TYPE_ENTITY: ch = kui_prop_entity(label, p, NULL); break;
    case KLY_TYPE_ASSET: {
        KuiPickSource src = { asset_count, asset_name, asset_id, c->ed };
        /* materials pick from the project's .kmat files */
        if (!f || !ed_shader_ref_source(c->ed, c->comp_name, f->name, &src)) ed_assets_scan(c->ed);
        ch = kui_prop_asset(label, p, &src);
        break;
    }
    default:
        if (!t) {
            kui_prop_readonly(label, "(unknown type %u)", type);
            break;
        }
        if (t->kind == KLY_KIND_ENUM || t->kind == KLY_KIND_BITMASK) {
            KlyTypeId ut = t->underlying ? t->underlying : KLY_TYPE_I32;
            int64_t v = kly_prim_get_i64(ut, p);
            const char *names[64];
            int64_t values[64];
            uint32_t n = KLY_MIN(t->constant_count, 64u);
            for (uint32_t i = 0; i < n; i++) {
                names[i] = t->constants[i].name;
                values[i] = t->constants[i].value;
            }
            ch = t->kind == KLY_KIND_ENUM ? kui_prop_enum(label, &v, names, values, n) : kui_prop_flags(label, &v, names, values, n);
            if (ch) kly_prim_set_i64(ut, p, v);
        } else if (t->kind == KLY_KIND_STRUCT) {
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            igSetNextItemOpen(true, ImGuiCond_Once);
            bool open = igTreeNodeEx_Str(label, ImGuiTreeNodeFlags_SpanAllColumns);
            if (open) {
                ch = draw_struct_fields(c, t, p);
                igTreePop();
            }
        } else if (t->kind == KLY_KIND_VECTOR) {
            KlyVecRaw *v = p;
            const KlyTypeDesc *et = t->elem_desc ? t->elem_desc : kly_types_get(c->reg, t->elem_type);
            uint32_t esz = et ? et->size : kly_prim_size(t->elem_type);
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            char hdr[128];
            snprintf(hdr, sizeof hdr, "%s (%u)", label, v->len);
            bool open = igTreeNodeEx_Str(hdr, ImGuiTreeNodeFlags_SpanAllColumns);
            igTableSetColumnIndex(1);
            igPushID_Str(label);
            if (igSmallButton(KUI_ICON_PLUS) && esz) {
                kly_vec_grow_raw(v, v->len + 1, esz);
                kly_value_init(c->reg, et ? et->id : t->elem_type, (uint8_t *)v->data + (size_t)esz * v->len, 1);
                v->len++;
                ch = true;
                c->started = c->finished = true;
            }
            igSameLine(0, 4);
            if (igSmallButton(KUI_ICON_TRASH) && v->len) {
                v->len--;
                kly_value_fini(c->reg, et ? et->id : t->elem_type, (uint8_t *)v->data + (size_t)esz * v->len, 1);
                ch = true;
                c->started = c->finished = true;
            }
            igPopID();
            if (open) {
                for (uint32_t i = 0; i < v->len && esz; i++) {
                    char el[64];
                    snprintf(el, sizeof el, "[%u]", i);
                    ch |= draw_value(c, el, NULL, et ? et->id : t->elem_type, (uint8_t *)v->data + (size_t)esz * i);
                }
                igTreePop();
            }
        }
        break;
    }
    gather(c);
    return ch;
}

/* ---- the panel ---- */

typedef struct IdList {
    KlyVec(KlyId) ids;
} IdList;
static void push_id(KlyId id, void *u) { kly_vec_push(&((IdList *)u)->ids, id); }

static void add_component_menu(KlyEditor *ed, KlyEntity e) {
    if (!kui_button(KUI_ICON_PLUS " Add Component")) {
        if (!igIsPopupOpen_Str("add_component", 0)) return;
    } else {
        igOpenPopup_Str("add_component", 0);
    }
    if (igBeginPopup("add_component", 0)) {
        KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
        for (uint32_t i = 0; i < kly_types_count(reg); i++) {
            const KlyTypeDesc *t = kly_types_get(reg, (KlyTypeId)i);
            if (!t || t->kind != KLY_KIND_STRUCT || !t->size) continue;
            KlyId id = kly_component_lookup(ed->ecs, t->name);
            if (!id || kly_has_id(ed->ecs, e, id)) continue;
            if (id == KLY_ID(KlyGuid) || id == KLY_ID(KlyName)) continue;
            if (id == kly_zone_raw_component(ed->ecs, false)) continue; /* kept zone data, not authored */
            if (igMenuItem_Bool(t->name, NULL, false, true)) {
                kly_undo_add_component(ed->undo, e, id, NULL);
                ed_zones_mark_dirty(ed, ed->zones.active);
            }
            ed_kui_anchor(t->name);
        }
        igEndPopup();
    }
}

/* Data a zone file holds that no registered type reads (KlyZoneRaw): one
 * read-only header per kept node. It is saved unchanged, and becomes the
 * real component once its game module loads. */
static void draw_kept(KlyEditor *ed, KlyEntity e) {
    KlyPathList names = { 0 };
    kly_zone_raw_names(ed->ecs, e, &names);
    kly_vec_foreach(char *, n, &names) {
        char title[160];
        snprintf(title, sizeof title, "%s (unknown, kept)", *n);
        igPushID_Str(*n);
        if (kui_component_header(title, KUI_ICON_WARNING, NULL)) {
            kui_text_accent(KUI_ICON_WARNING " Unknown component %s: kept.", *n);
            kui_text_dim("No loaded type reads it (is its game module built? see the Console). It is saved "
                         "exactly as it was written.");
        }
        ed_kui_anchor(title);
        igPopID();
    }
    kly_fs_list_free(&names);
}

static void draw_component(KlyEditor *ed, KlyEntity e, KlyId id, bool locked) {
    if (id == kly_zone_raw_component(ed->ecs, false)) {
        draw_kept(ed, e);
        return;
    }
    const KlyTypeDesc *t = kly_component_type(ed->ecs, id);
    if (!t) return;
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    KuiHeaderAction act = KUI_HEADER_NONE;
    igPushID_Str(t->name);
    bool open = kui_component_header(t->name, NULL, locked ? NULL : &act);
    if (act == KUI_HEADER_REMOVE) {
        kly_undo_remove_component(ed->undo, e, id);
        ed_zones_mark_dirty(ed, ed->zones.active);
        igPopID();
        return;
    }
    if (act == KUI_HEADER_RESET) {
        void *v = kly_get_mut_id(ed->ecs, e, id);
        kly_undo_capture(ed->undo, e, id);
        kly_value_fini(reg, t->id, v, 1);
        kly_value_init(reg, t->id, v, 1);
        kly_undo_commit(ed->undo, e, id, "Reset component");
    }
    if (open && t->size) {
        void *v = kly_get_mut_id(ed->ecs, e, id);
        /* Copy from before this frame's widgets (the undo "before"). */
        void *before = kly_alloc(KLY_MAX(t->size, 16u));
        kly_value_init(reg, t->id, before, 1);
        kly_value_copy(reg, t->id, before, v, 1);
        DrawCtx c = { ed, reg, t->name, false, false, false, .entity = locked ? 0 : e };
        if (locked) igBeginDisabled(true);
        bool custom = ed_ext_draw_inspector(ed, t->name, e, v);
        if (custom) {
            c.changed = !kly_value_equal(reg, t->id, before, v);
            c.started = c.finished = c.changed;
        } else if (kui_props_begin("fields")) {
            c.changed = draw_struct_fields(&c, t, v);
            kui_props_end();
        }
        if (locked) igEndDisabled();
        bool capturing = kly_undo_capturing(ed->undo, e, id);
        if (!capturing && (c.started || c.changed || c.finished)) {
            kly_undo_capture_value(ed->undo, e, id, before);
            capturing = true;
        }
        if (capturing && (c.finished || (c.changed && !igIsAnyItemActive()))) {
            char label[96];
            snprintf(label, sizeof label, "Edit %s", t->name);
            if (kly_undo_commit(ed->undo, e, id, label)) ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
        }
        kly_value_fini(reg, t->id, before, 1);
        kly_free(before);
    }
    igPopID();
}

/* The Graph panel's selected node, edited through the graph's undo stack. */
static void graph_node_inspector(KlyEditor *ed, KlyGraph *g, KlyGraphId id) {
    KlyGraphNode n;
    if (!kly_graph_node(g, id, &n)) return;
    const KlyGraphType *gt = kly_graph_get_type(g);
    const char *title = n.type;
    for (uint32_t k = 0; k < kly_graph_type_node_count(gt); k++) {
        KlyGraphNodeInfo info;
        if (kly_graph_type_node_info(gt, k, &info) && strcmp(info.name, n.type) == 0 && info.title) title = info.title;
    }
    if (ed->font_bold) igPushFont(ed->font_bold, 0.0f);
    kui_text_accent(KUI_ICON_GRAPH " %s", title);
    if (ed->font_bold) igPopFont();
    ed_kui_anchor("inspector.graph_node");
    if (kui_props_begin("node")) {
        kui_prop_readonly("Node", "#%u  %s", id, n.type);
        kui_prop_readonly("Position", "%.0f, %.0f", (double)n.pos.x, (double)n.pos.y);
        kui_props_end();
    }
    const KlyTypeDesc *t = n.props && n.props_type ? kly_types_get(ed->graph_types, n.props_type) : NULL;
    if (!t || !t->size) {
        kui_text_dim("This node has no properties.");
        return;
    }
    void *v = kly_alloc(KLY_MAX(t->size, 16u));
    kly_value_init(ed->graph_types, t->id, v, 1);
    kly_value_copy(ed->graph_types, t->id, v, n.props, 1);
    DrawCtx c = { .ed = ed, .reg = ed->graph_types, .comp_name = t->name, .graph = g, .node = id };
    igPushID_Int((int)id);
    if (kui_component_header(t->name, KUI_ICON_GRAPH, NULL) && kui_props_begin("props")) {
        c.changed = draw_struct_fields(&c, t, v);
        kui_props_end();
    }
    igPopID();
    bool differs = c.changed && !kly_value_equal(ed->graph_types, t->id, v, n.props);
    if (differs) {
        if (!ed->graph_props_gesture) {
            char label[96];
            snprintf(label, sizeof label, "Edit %s", title);
            kly_graph_begin(g, label);
            ed->graph_props_gesture = true;
            ed->graph_props_node = id;
        }
        kly_graph_set_props(g, id, v); /* coalesces inside the gesture */
    }
    if (ed->graph_props_gesture && (c.finished || !igIsAnyItemActive())) {
        kly_graph_end(g);
        ed->graph_props_gesture = false;
    }
    kly_value_fini(ed->graph_types, t->id, v, 1);
    kly_free(v);
}

void ed_inspector_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    /* Whichever was selected last: an entity, or a node in the Graph panel. */
    if (ed->selected != ed->inspector_entity) {
        ed->inspector_entity = ed->selected;
        ed->entity_sel_frame = ed->frame_index + 1;
    }
    KlyGraph *graph = NULL;
    KlyGraphId gnode = ed_graph_selected_node(ed, &graph);
    if (gnode && ed->graph_sel_frame >= ed->entity_sel_frame) {
        graph_node_inspector(ed, graph, gnode);
        return;
    }
    if (ed->graph_props_gesture && graph) { /* selection moved on mid-gesture */
        kly_graph_end(graph);
        ed->graph_props_gesture = false;
    }
    KlyEntity e = ed->selected;
    if (!e || !kly_entity_alive(ed->ecs, e)) {
        kui_text_dim("Select an entity in the viewport or the outliner.");
        return;
    }
    KlyZoneKey zone = ed_entity_zone(ed, e);
    bool locked = zone != ed->zones.active;
    /* Name (KlyName goes through the same undo path as any component). */
    const char *nm = kly_entity_name(ed->ecs, e);
    char name[128];
    snprintf(name, sizeof name, "%s", nm ? nm : "");
    if (ed->font_bold) igPushFont(ed->font_bold, 0.0f);
    igSetNextItemWidth(-FLT_MIN);
    if (locked) igBeginDisabled(true);
    bool name_changed = igInputText("##name", name, sizeof name, 0, NULL, NULL);
    ed_kui_anchor("inspector.name");
    bool name_done = igIsItemDeactivatedAfterEdit();
    if (locked) igEndDisabled();
    if (ed->font_bold) igPopFont();
    if (name_changed || name_done) {
        if (!kly_has(ed->ecs, e, KlyName)) kly_entity_set_name(ed->ecs, e, "");
        if (!kly_undo_capturing(ed->undo, e, KLY_ID(KlyName))) kly_undo_capture(ed->undo, e, KLY_ID(KlyName));
        kly_entity_set_name(ed->ecs, e, name);
        if (name_done) kly_undo_commit(ed->undo, e, KLY_ID(KlyName), "Rename");
    }
    char zid[KLY_ZONE_ID_MAX] = "-";
    if (zone && ed->zones.world) kly_zone_id_format(kly_world_zone_anchor(ed->zones.world, zone), zid, sizeof zid);
    if (kui_props_begin("entity")) {
        kui_prop_readonly("GUID", "0x%016llx", (unsigned long long)kly_entity_guid(ed->ecs, e));
        kui_prop_readonly("Zone", "%s", zid);
        KlyEntity parent = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
        if (parent) kui_prop_readonly("Parent", "%s", kly_entity_name(ed->ecs, parent) ? kly_entity_name(ed->ecs, parent) : "?");
        kui_props_end();
    }
    if (locked) {
        kui_text_accent(KUI_ICON_LOCK " Locked: this entity belongs to zone %s.", zid);
        if (kui_button("Make this zone active")) {
            KlyEntity sel = e;
            kly_editor_set_active_zone(ed, kly_world_key(ed->zones.world), kly_world_zone_anchor(ed->zones.world, zone));
            ed->selected = sel;
            return;
        }
    }
    IdList ids = { 0 };
    kly_entity_each_id(ed->ecs, e, push_id, &ids);
    g_key_req.pending = false;
    kly_vec_foreach(KlyId, id, &ids.ids) {
        if (kly_id_is_pair(*id) || *id == KLY_ID(KlyGuid) || *id == KLY_ID(KlyName)) continue;
        if (!kly_entity_alive(ed->ecs, e)) break;
        if (kly_has_id(ed->ecs, e, *id)) draw_component(ed, e, *id, locked);
    }
    kly_vec_free(&ids.ids);
    if (g_key_req.pending && kly_entity_alive(ed->ecs, g_key_req.e)) {
        g_key_req.pending = false;
        ed_anim_key_field(ed, g_key_req.e, g_key_req.comp, g_key_req.field);
    }
    igSpacing();
    if (!locked && kly_entity_alive(ed->ecs, e)) add_component_menu(ed, e);
}
