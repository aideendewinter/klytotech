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
#include "kly/portal.h"
#include "kly/fs.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/serial.h"
#include "kly/module.h"
#include "kly/physics.h"
#include "kly/runtime.h"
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
    char where[160];       /* enclosing struct / vector / element labels ("bindings/[0]/") */
    /* the live view (Play): the entity whose fields a right click watches,
     * and every field read-only (the game is running) */
    uint64_t watch_guid;
    bool all_read_only;
} DrawCtx;

/* The field the user asked to key this frame (applied after drawing). */
static struct {
    bool pending;
    KlyEntity e;
    char comp[64], field[160];
} g_key_req;

/* The prefab override the user asked to revert this frame (field empty:
 * the whole component), applied after drawing. */
static struct {
    bool pending;
    KlyEntity e;
    char comp[64], field[64];
} g_revert_req;

static void ask_revert(KlyEntity e, const char *comp, const char *field) {
    g_revert_req.pending = true;
    g_revert_req.e = e;
    snprintf(g_revert_req.comp, sizeof g_revert_req.comp, "%s", comp);
    snprintf(g_revert_req.field, sizeof g_revert_req.field, "%s", field ? field : "");
}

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

/* An integer field with KLY_ENUM names: a list of them (a value without a
 * name shows as its number). */
static bool enum_field(DrawCtx *c, const char *label, const char *spec, KlyTypeId type, void *p) {
    enum { MAX = 64 };
    KlyStr ns[MAX];
    int64_t values[MAX + 1];
    uint32_t n = KLY_MIN(kly_enum_spec_parse(spec, ns, values, MAX), (uint32_t)MAX);
    char buf[MAX + 1][48];
    const char *names[MAX + 1];
    int64_t v = kly_prim_get_i64(type, p);
    bool known = false;
    for (uint32_t i = 0; i < n; i++) {
        snprintf(buf[i], sizeof buf[i], "%.*s", (int)ns[i].len, ns[i].ptr);
        names[i] = buf[i];
        known |= values[i] == v;
    }
    uint32_t count = n;
    if (!known) {
        snprintf(buf[n], sizeof buf[n], "%lld", (long long)v);
        names[n] = buf[n];
        values[n] = v;
        count++;
    }
    bool ch = ed_prop_enum_raw(label, &v, names, values, count);
    char an[200];
    snprintf(an, sizeof an, "inspector.field.%s.%s%s", c->comp_name, c->where, label);
    ed_kui_anchor(an);
    if (ch) kly_prim_set_i64(type, p, v);
    return ch;
}

/* A string field with KLY_ENUM names: one of them, or empty (the field's
 * default); a value not in the list (typed in a file) stays listed. */
static bool string_enum_field(DrawCtx *c, const char *label, const char *spec, char **p) {
    enum { MAX = 32 };
    KlyStr ns[MAX];
    int64_t ids[MAX];
    uint32_t n = KLY_MIN(kly_enum_spec_parse(spec, ns, ids, MAX), (uint32_t)MAX);
    char buf[MAX + 2][48];
    const char *names[MAX + 2];
    int64_t values[MAX + 2];
    const char *cur = *p ? *p : "";
    int64_t v = 0;
    uint32_t count = 0;
    snprintf(buf[count], sizeof buf[count], "(default)");
    values[count] = 0;
    names[count] = buf[count];
    count++;
    for (uint32_t i = 0; i < n; i++, count++) {
        snprintf(buf[count], sizeof buf[count], "%.*s", (int)ns[i].len, ns[i].ptr);
        names[count] = buf[count];
        values[count] = count;
        if (cur[0] && strcmp(cur, buf[count]) == 0) v = count;
    }
    if (cur[0] && !v) { /* not one of the names */
        snprintf(buf[count], sizeof buf[count], "%s", cur);
        names[count] = buf[count];
        values[count] = v = count;
        count++;
    }
    int64_t before = v;
    bool ch = ed_prop_enum_raw(label, &v, names, values, count) && v != before;
    char an[200];
    snprintf(an, sizeof an, "inspector.field.%s.%s%s", c->comp_name, c->where, label);
    ed_kui_anchor(an);
    if (ch) {
        kly_free(*p);
        *p = v > 0 && v < (int64_t)count ? kly_strdup(names[v]) : NULL;
    }
    return ch;
}

/* ---- reference pickers ----
 * Fields that reference something (reflect.h, "References") get a
 * drop-down of the things that fit, a pick button for entities (viewport,
 * outliner) and zones (Zone Map), drops from the Assets panel for assets,
 * and a Copy button for the value as files store it. */

enum { REF_ASSET, REF_ENTITY, REF_GUID, REF_ZONE };

bool ed_ref_picking_entity(const KlyEditor *ed) {
    return ed->ref_pick.kind == ED_PICK_ENTITY || ed->ref_pick.kind == ED_PICK_GUID;
}
bool ed_ref_picking_zone(const KlyEditor *ed) { return ed->ref_pick.kind == ED_PICK_ZONE; }
void ed_ref_pick_cancel(KlyEditor *ed) { memset(&ed->ref_pick, 0, sizeof ed->ref_pick); }

void ed_ref_pick_entity(KlyEditor *ed, KlyEntity e) {
    if (!ed_ref_picking_entity(ed) || !e) return;
    ed->ref_pick.result = ed->ref_pick.kind == ED_PICK_GUID ? kly_entity_guid(ed->ecs, e) : e;
    ed->ref_pick.has_result = true;
    ed->ref_pick.kind = ED_PICK_NONE;
}

void ed_ref_pick_zone(KlyEditor *ed, KlyZoneKey z) {
    if (!ed_ref_picking_zone(ed) || !z) return;
    ed->ref_pick.result = z;
    ed->ref_pick.has_result = true;
    ed->ref_pick.kind = ED_PICK_NONE;
}

typedef struct RefSrc {
    KlyVec(uint64_t) ids;
    KlyVec(char *) names;
    KlyEditor *ed;          /* thumbnails: */
    uint32_t thumb_kind;    /* ed_gpu_thumbnail kind (2 images, 3 materials), 0 = none */
} RefSrc;
static uint64_t rs_thumb(void *u, uint32_t i) {
    RefSrc *s = u;
    KlyAssetDb *db = s->ed ? kly_editor_assets(s->ed) : NULL;
    KlyAssetInfo info;
    if (!s->ed->gpu || !db || !kly_assets_info(db, s->ids.data[i], &info)) return 0;
    return ed_gpu_thumbnail(s->ed->gpu, info.ref, info.cook_key, s->thumb_kind);
}
static uint32_t rs_count(void *u) { return ((RefSrc *)u)->ids.len; }
static const char *rs_name(void *u, uint32_t i) { return ((RefSrc *)u)->names.data[i]; }
static uint64_t rs_id(void *u, uint32_t i) { return ((RefSrc *)u)->ids.data[i]; }
static void rs_push(RefSrc *s, uint64_t id, const char *name) {
    kly_vec_push(&s->ids, id);
    kly_vec_push(&s->names, kly_strdup(name));
}
static void rs_free(RefSrc *s) {
    kly_vec_foreach(char *, n, &s->names) kly_free(*n);
    kly_vec_free(&s->names);
    kly_vec_free(&s->ids);
}
static bool rs_has(const RefSrc *s, uint64_t id) {
    kly_vec_foreach(const uint64_t, x, &s->ids) if (*x == id) return true;
    return false;
}

/* Named entities resident in the editor (handles or GUIDs). */
static void entity_source(KlyEditor *ed, bool guid, RefSrc *out) {
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        for (uint32_t i = 0; i < it.count; i++) {
            const KlyName *nm = &kly_field(&it, KlyName, 0)[i];
            if (!nm->name || !nm->name[0]) continue;
            KlyEntity e = it.entities[i];
            if (!ed_entity_zone(ed, e)) continue; /* zones and worlds themselves */
            rs_push(out, guid ? kly_entity_guid(ed->ecs, e) : e, nm->name);
        }
    }
    kly_query_free(ed->ecs, q);
}

/* Every zone of every world: "World / Name (x+0000.y+0000.z+0000)". */
static void zone_source(KlyEditor *ed, RefSrc *out) {
    for (uint32_t wi = 0; wi < kly_project_world_count(ed->project); wi++) {
        KlyWorld *w = kly_project_world_at(ed->project, wi);
        for (uint32_t i = 0; i < kly_world_zone_count(w); i++) {
            KlyZoneKey z = kly_world_zone_at(w, i);
            char id[KLY_ZONE_ID_MAX], name[256];
            kly_zone_id_format(kly_world_zone_anchor(w, z), id, sizeof id);
            const char *dn = kly_world_zone_display_name(w, z);
            if (dn && dn[0]) snprintf(name, sizeof name, "%s / %s (%s)", kly_world_display_name(w), dn, id);
            else snprintf(name, sizeof name, "%s / %s", kly_world_display_name(w), id);
            rs_push(out, z, name);
        }
    }
}

/* The graph type a .kgraph file declares (its first line), cached by GUID
 * per asset generation. */
static bool kgraph_is(KlyEditor *ed, uint64_t guid, const char *path, KlyStr type) {
    KlyMap *cache = &ed->kgraph_types;
    if (ed->kgraph_types_gen != ed_asset_generation(ed) + 1) {
        kly_map_clear(cache);
        ed->kgraph_types_gen = ed_asset_generation(ed) + 1;
    }
    uint64_t h;
    if (!kly_map_get(cache, guid, &h)) {
        KlyStrBuf full = { 0 };
        kly_sb_appendf(&full, "%s/assets/%s", ed->root, path);
        size_t n = 0;
        char *t = kly_fs_read(kly_sb_cstr(&full), &n);
        kly_sb_free(&full);
        h = 0;
        const char *k = t ? strstr(t, "type=\"") : NULL;
        if (k && k - t < 256) {
            const char *e = strchr(k + 6, '"');
            if (e) h = kly_hash_bytes(k + 6, (size_t)(e - k - 6), 0) | 1u;
        }
        kly_free(t);
        kly_map_set(cache, guid, h);
    }
    return h == (kly_hash_bytes(type.ptr, type.len, 0) | 1u);
}

static bool ext_in(KlyStr ext, const char *list) {
    for (const char *s = list; *s;) {
        const char *e = strchr(s, ' ');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (ext.len == n && !strncmp(ext.ptr, s, n)) return true;
        if (!e) break;
        s = e + 1;
    }
    return false;
}

/* Does an asset path fit one kind token? */
static bool kind_fits(KlyEditor *ed, KlyStr tok, uint64_t guid, const char *path) {
    KlyStr ext = kly_path_extension(kly_str(path));
    char t[64];
    snprintf(t, sizeof t, "%.*s", KLY_STR_ARG(tok));
    if (!strcmp(t, "model")) return ext_in(ext, "gltf glb");
    if (!strcmp(t, "image")) return ext_in(ext, "png jpg jpeg tga hdr ktx2");
    if (!strcmp(t, "audio")) return ext_in(ext, "wav ogg flac mp3");
    if (!strncmp(t, "kgraph:", 7))
        return kly_str_eq_c(ext, "kgraph") && kgraph_is(ed, guid, path, (KlyStr){ tok.ptr + 7, tok.len - 7 });
    return kly_str_eq(ext, tok);
}

static void asset_source(KlyEditor *ed, const char *kinds, const char *comp, const char *field, RefSrc *out) {
    /* Library items (clips, skeletons, skinned meshes) and materials come
     * from their tools; plain assets from the database. */
    if (kinds && kinds[0] == '@') {
        static const char *const lib[][3] = { { "@clip", "KlyAnimPlayer", "clip" },
                                              { "@skeleton", "KlyAnimRig", "skeleton" },
                                              { "@skinned_mesh", "KlySkinnedMesh", "mesh" } };
        for (uint32_t i = 0; i < KLY_ARRAY_COUNT(lib); i++) {
            KuiPickSource s;
            if (strcmp(kinds, lib[i][0]) != 0 || !ed_anim_ref_source(ed, lib[i][1], lib[i][2], &s)) continue;
            for (uint32_t k = 0; k < s.count(s.user); k++) rs_push(out, s.id(s.user, k), s.name(s.user, k));
        }
        return;
    }
    KuiPickSource s;
    if (comp && field && !kinds && ed_anim_ref_source(ed, comp, field, &s)) {
        for (uint32_t k = 0; k < s.count(s.user); k++) rs_push(out, s.id(s.user, k), s.name(s.user, k));
        return;
    }
    ed_assets_scan(ed);
    for (uint32_t i = 0; i < ed->asset_names.len; i++) {
        const char *path = ed->asset_names.data[i];
        uint64_t g = ed->asset_guids.data[i];
        bool fits = !kinds || !kinds[0];
        for (const char *k = kinds; k && *k && !fits;) {
            const char *e = strchr(k, ' ');
            size_t n = e ? (size_t)(e - k) : strlen(k);
            fits = n && kind_fits(ed, (KlyStr){ k, n }, g, path);
            if (!e) break;
            k = e + 1;
        }
        if (fits) rs_push(out, g, path);
    }
    /* the built-in shapes fit every model field (they are no files) */
    bool models = false;
    for (const char *k = kinds; k && *k && !models;) {
        const char *e = strchr(k, ' ');
        size_t n = e ? (size_t)(e - k) : strlen(k);
        models = n == 5 && !strncmp(k, "model", 5);
        if (!e) break;
        k = e + 1;
    }
    for (uint32_t sh = KLY_BUILTIN_CUBE; models && sh < KLY_BUILTIN_SHAPE_COUNT; sh++) {
        char label[48];
        snprintf(label, sizeof label, "Built-in: %s", kly_builtin_shape_name((KlyBuiltinShape)sh));
        rs_push(out, kly_builtin_model((KlyBuiltinShape)sh), label);
    }
}

static bool ref_field(DrawCtx *c, const char *label, const KlyFieldDesc *f, uint64_t *p, int kind) {
    KlyEditor *ed = c->ed;
    char key[256], an[320], val[32];
    snprintf(key, sizeof key, "%s:%s%s", c->comp_name, c->where, label);
    bool ch = false;
    EdRefPick *rp = &ed->ref_pick;
    if (rp->has_result && c->entity && rp->entity == c->entity && !strcmp(rp->key, key)) {
        if (*p != rp->result) {
            *p = rp->result;
            ch = true;
            c->started = c->finished = true;
        }
        ed_ref_pick_cancel(ed);
    }
    RefSrc src = { 0 };
    switch (kind) {
    case REF_ENTITY: entity_source(ed, false, &src); break;
    case REF_GUID: entity_source(ed, true, &src); break;
    case REF_ZONE: zone_source(ed, &src); break;
    default: asset_source(ed, f ? f->asset_kind : NULL, c->comp_name, f ? f->name : NULL, &src); break;
    }
    kui_prop_label(label, NULL);
    bool pickable = kind != REF_ASSET && c->entity;
    float bw = igGetFrameHeight();
    igSetNextItemWidth(-(bw + 6) * (pickable ? 2.0f : 1.0f));
    igPushID_Str(key);
    KuiPickSource ks = { rs_count, rs_name, rs_id, &src, NULL };
    const char *ak = kind == REF_ASSET && f ? f->asset_kind : NULL;
    bool kmat = ak && !strcmp(ak, "kmat");
    if (kmat || (ak && !strcmp(ak, "image"))) { /* materials and images show their thumbnails */
        src.ed = ed;
        src.thumb_kind = kmat ? 3u : 2u;
        ks.thumb = rs_thumb;
    }
    if (kmat) igSetNextItemWidth(-(bw + 6) * 2.0f);
    ch |= kui_prop_asset(NULL, p, &ks);
    snprintf(an, sizeof an, "inspector.field.%s.%s%s", c->comp_name, c->where, label);
    ed_kui_anchor(an);
    ed_kui_anchor(label); /* by the field's name too */
    if (kind == REF_ASSET && igBeginDragDropTarget()) {
        const ImGuiPayload *pl = igAcceptDragDropPayload("KLY_ASSET", 0);
        if (pl && pl->Delivery && pl->DataSize == (int)sizeof(uint64_t)) {
            uint64_t g;
            memcpy(&g, pl->Data, sizeof g);
            if (rs_has(&src, g) || !src.ids.len) {
                if (*p != g) {
                    *p = g;
                    ch = true;
                    c->started = c->finished = true;
                }
            } else {
                ed_toast(ed, "That asset doesn't fit %s (%s)", label, f && f->asset_kind ? f->asset_kind : "asset");
            }
        }
        igEndDragDropTarget();
    }
    if (pickable) {
        bool armed = rp->kind != ED_PICK_NONE && rp->entity == c->entity && !strcmp(rp->key, key);
        igSameLine(0, 4);
        if (armed) igPushStyleColor_U32(ImGuiCol_Button, igGetColorU32_Col(ImGuiCol_ButtonActive, 1.0f));
        bool click = igSmallButton(KUI_ICON_CROSSHAIRS);
        if (armed) igPopStyleColor(1);
        snprintf(an, sizeof an, "inspector.pick.%s.%s%s", c->comp_name, c->where, label);
        ed_kui_anchor(an);
        if (igIsItemHovered(0))
            igSetTooltip(kind == REF_ZONE ? "Pick a zone on the Zone Map" : "Pick an entity in the viewport or the outliner");
        if (click) {
            if (armed) {
                ed_ref_pick_cancel(ed);
            } else {
                memset(rp, 0, sizeof *rp);
                rp->kind = kind == REF_ZONE ? ED_PICK_ZONE : kind == REF_GUID ? ED_PICK_GUID : ED_PICK_ENTITY;
                rp->entity = c->entity;
                snprintf(rp->key, sizeof rp->key, "%s", key);
                if (kind == REF_ZONE) kly_editor_show_panel(ed, "Zone Map", true);
            }
        }
    }
    /* What files store: the target's GUID for entity handles. */
    uint64_t shown = kind == REF_ENTITY && *p && kly_entity_alive(ed->ecs, *p) ? kly_entity_guid(ed->ecs, *p) : *p;
    snprintf(val, sizeof val, "%llu", (unsigned long long)shown);
    snprintf(an, sizeof an, "inspector.copy.%s.%s%s", c->comp_name, c->where, label);
    kui_copy_button(an, val);
    if (kmat) ed_material_edit_button(ed, c->comp_name, label, *p);
    igPopID();
    rs_free(&src);
    return ch;
}

/* Reference pickers for panels that edit data outside the ECS (timeline
 * inspectors): the same drop-down, pick button and Copy as the Inspector's,
 * anchored inspector.field.<scope>.<label> / inspector.pick.<scope>.<label>.
 * Inside a kui_props table. */
bool ed_ref_guid_field(KlyEditor *ed, const char *scope, const char *label, uint64_t *guid) {
    DrawCtx c = { .ed = ed, .reg = kly_ecs_types(ed->ecs), .comp_name = scope, .where = "", .entity = ED_REF_OWNER };
    return ref_field(&c, label, NULL, guid, REF_GUID);
}

bool ed_ref_asset_field(KlyEditor *ed, const char *scope, const char *label, const char *kinds, uint64_t *guid) {
    DrawCtx c = { .ed = ed, .reg = kly_ecs_types(ed->ecs), .comp_name = scope, .where = "" };
    KlyFieldDesc f = { .name = label, .asset_kind = kinds, .asset_ref = true };
    return ref_field(&c, label, &f, guid, REF_ASSET);
}

/* The live view's field menu (right click on its row): Watch, in the Play
 * panel. Opened by hand so it works on read-only (disabled) fields. */
static void watch_menu(DrawCtx *c, const char *path) {
    char pid[200];
    snprintf(pid, sizeof pid, "watch.%s", path);
    ImVec2 mn = igGetItemRectMin(), mx = igGetItemRectMax();
    if (igIsMouseClicked_Bool(ImGuiMouseButton_Right, false) && igIsMouseHoveringRect(ed_v2(igGetWindowPos().x, mn.y), mx, true))
        igOpenPopup_Str(pid, 0);
    if (igBeginPopup(pid, 0)) {
        char label[240];
        snprintf(label, sizeof label, KUI_ICON_EYE "  Watch %s.%s", c->comp_name, path);
        if (igMenuItem_Bool(label, NULL, false, true)) kly_editor_play_watch_add(c->ed, c->watch_guid, c->comp_name, path);
        char an[240];
        snprintf(an, sizeof an, "inspector.watch.%s.%s", c->comp_name, path);
        ed_kui_anchor(an);
        igEndPopup();
    }
}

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
        char disp[96];
        ed_field_display_name(f, shown, disp, sizeof disp);
        if (pin_driven) {
            ed_kui_next_display(disp, f->name);
            kui_prop_readonly(shown, KUI_ICON_LINK " connected");
            ed_kui_next_display(NULL, NULL);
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
        /* a struct's own fields disable themselves (and keep their menus) */
        bool ro = f->read_only || (c->all_read_only && !(fd && fd->kind == KLY_KIND_STRUCT && n == 1));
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
            /* shown by its display name, the field's own on hover */
            char row[112];
            if (n > 1) snprintf(row, sizeof row, "%s [%u]", disp, k);
            else snprintf(row, sizeof row, "%s", disp);
            ed_kui_next_display(row, f->name);
            /* a prefab instance's overridden field: a revert arrow by its label */
            bool rev = k == 0 && c->entity && !c->graph && !c->prefix[0] &&
                       ed_prefab_field_overridden(c->ed, c->entity, c->comp_name, f->name);
            if (rev) {
                ed_kui_revert.armed = true;
                ed_kui_revert.clicked = false;
                snprintf(ed_kui_revert.anchor, sizeof ed_kui_revert.anchor, "inspector.revert.%s.%s", c->comp_name, f->name);
            }
            if (ro) igBeginDisabled(true);
            /* every widget of the field is also anchored inspector.field.<component>.<where><label> */
            char scope[200], prev_scope[200];
            snprintf(scope, sizeof scope, "inspector.field.%s.%s", c->comp_name, c->where);
            ed_kui_anchor_scope(scope, prev_scope, sizeof prev_scope);
            changed |= draw_value(c, label, f, ft, (uint8_t *)fp + (size_t)stride * k);
            ed_kui_anchor_scope(prev_scope, NULL, 0);
            if (ro) igEndDisabled();
            if (rev && ed_kui_revert.clicked) ask_revert(c->entity, c->comp_name, f->name);
            ed_kui_revert.armed = false;
            ed_kui_next_display(NULL, NULL);
            c->prefix[plen] = 0;
            if (c->watch_guid && k == 0 && !(fd && fd->kind == KLY_KIND_STRUCT)) watch_menu(c, path);
            if (key && ed_kui_key.clicked) {
                g_key_req.pending = true;
                g_key_req.e = c->entity;
                snprintf(g_key_req.comp, sizeof g_key_req.comp, "%s", c->comp_name);
                snprintf(g_key_req.field, sizeof g_key_req.field, "%s", path);
            }
            ed_kui_key.armed = false;
        }
    }
    return changed;
}

/* Reflected fields of a value outside the ECS (a tile spawn's components,
 * ed_tileset.c), inside a kui_props table: the Inspector's widgets. True
 * when a field changed; *done when the gesture ended (commit then). */
bool ed_reflect_fields(KlyEditor *ed, const char *scope, uint32_t type, void *value, bool *done) {
    const KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    const KlyTypeDesc *t = kly_types_get(reg, (KlyTypeId)type);
    if (!t) return false;
    DrawCtx c = { .ed = ed, .reg = reg, .comp_name = scope, .where = "" };
    c.changed = draw_struct_fields(&c, t, value);
    if (done) *done = c.finished || (c.changed && !igIsAnyItemActive());
    return c.changed;
}

/* KLY_PHYSICS_LAYER / KLY_LAYER_MASK: the project's layer names (Project
 * Settings > Physics Layers). One layer: a list. A mask: a checkbox per
 * layer, 0 shown as "Everything". */
static bool layer_field(DrawCtx *c, const char *label, bool mask, KlyTypeId type, void *p) {
    KlyPhysicsLayers layers;
    const KlyKdlNode *n = c->ed->project ? kly_kdl_child(&kly_project_extras(c->ed->project)->root, "physics-layers") : NULL;
    kly_physics_layers_read(&layers, n);
    int64_t v = kly_prim_get_i64(type, p);
    bool ch = false;
    kui_prop_label(label, NULL);
    char id[112], preview[160];
    snprintf(id, sizeof id, "##%s", label);
    igSetNextItemWidth(-FLT_MIN);
    if (!mask) {
        snprintf(preview, sizeof preview, "%s", v >= 0 && v < KLY_LAYER_COUNT ? layers.names[v] : "?");
        if (igBeginCombo(id, preview, ImGuiComboFlags_HeightLarge)) {
            for (int64_t l = 0; l < KLY_LAYER_COUNT; l++) {
                if (igSelectable_Bool(layers.names[l], l == v, 0, ed_v2(0, 0)) && l != v) {
                    kly_prim_set_i64(type, p, l);
                    ch = true;
                }
            }
            igEndCombo();
        }
    } else {
        uint32_t m = (uint32_t)v;
        if (!m) snprintf(preview, sizeof preview, "Everything");
        else {
            preview[0] = 0;
            for (uint32_t l = 1; l < KLY_LAYER_COUNT; l++)
                if ((m >> l) & 1u) {
                    size_t used = strlen(preview);
                    snprintf(preview + used, sizeof preview - used, "%s%s", used ? ", " : "", layers.names[l]);
                }
        }
        if (igBeginCombo(id, preview, ImGuiComboFlags_HeightLarge)) {
            bool all = !m;
            if (igCheckbox("Everything", &all) && all) {
                m = 0;
                ch = true;
            }
            for (uint32_t l = 1; l < KLY_LAYER_COUNT; l++) {
                bool on = !m || ((m >> l) & 1u);
                if (igCheckbox(layers.names[l], &on)) {
                    uint32_t cur = m ? m : 0xfffeu; /* "Everything" made explicit */
                    m = on ? cur | (1u << l) : cur & ~(1u << l);
                    if (m == 0xfffeu) m = 0;
                    else if (!m) m = 1u; /* nothing: only Auto, which no body is on */
                    ch = true;
                }
            }
            igEndCombo();
        }
        if (ch) kly_prim_set_i64(type, p, (int64_t)m);
    }
    if (ch) c->started = c->finished = true;
    return ch;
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
            ch = ref_field(c, label, f, p, REF_ENTITY);
        } else if (f && f->entity_guid && kly_prim_size(type) == 8) {
            ch = ref_field(c, label, f, p, REF_GUID);
        } else if (f && f->zone_ref && kly_prim_size(type) == 8) {
            ch = ref_field(c, label, f, p, REF_ZONE);
        } else if (f && f->asset_ref && kly_prim_size(type) == 8) {
            ch = ref_field(c, label, f, p, REF_ASSET);
        } else if (f && (f->physics_layer || f->layer_mask)) {
            ch = layer_field(c, label, f->layer_mask, type, p);
        } else if (f && f->enum_names && f->enum_names[0]) {
            ch = enum_field(c, label, f->enum_names, type, p);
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
        if (f && f->enum_names && f->enum_names[0]) {
            ch = string_enum_field(c, label, f->enum_names, s);
            break;
        }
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
        if (f && f->point && c->entity && !c->graph && !c->prefix[0] && !c->where[0]) {
            /* KLY_POINT: "pick position in viewport" (ed_fields.c) */
            igTableNextRow(0, 0);
            igTableSetColumnIndex(1);
            ed_fields_point_button(c->ed, c->entity, c->comp_name, f->name, f->point_zone);
        }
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
    case KLY_TYPE_ENTITY: ch = ref_field(c, label, f, p, REF_ENTITY); break;
    case KLY_TYPE_ASSET: ch = ref_field(c, label, f, p, REF_ASSET); break;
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
            ch = t->kind == KLY_KIND_ENUM ? ed_prop_enum_raw(label, &v, names, values, n) : ed_prop_flags_raw(label, &v, names, values, n);
            if (ch) kly_prim_set_i64(ut, p, v);
        } else if (t->kind == KLY_KIND_STRUCT) {
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            igSetNextItemOpen(true, ImGuiCond_Once);
            char disp[128], node[256];
            bool named = ed_kui_take_display(disp, sizeof disp);
            snprintf(node, sizeof node, "%s##%s", named ? disp : label, label);
            bool open = igTreeNodeEx_Str(node, ImGuiTreeNodeFlags_SpanAllColumns);
            if (open) {
                size_t wl = strlen(c->where);
                snprintf(c->where + wl, sizeof c->where - wl, "%s/", label);
                ch = draw_struct_fields(c, t, p);
                c->where[wl] = 0;
                igTreePop();
            }
        } else if (t->kind == KLY_KIND_VECTOR) {
            KlyVecRaw *v = p;
            const KlyTypeDesc *et = t->elem_desc ? t->elem_desc : kly_types_get(c->reg, t->elem_type);
            uint32_t esz = et ? et->size : kly_prim_size(t->elem_type);
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            char hdr[300], disp[128];
            bool named = ed_kui_take_display(disp, sizeof disp);
            snprintf(hdr, sizeof hdr, "%s (%u)##%s", named ? disp : label, v->len, label);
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
                size_t wl = strlen(c->where);
                snprintf(c->where + wl, sizeof c->where - wl, "%s/", label);
                for (uint32_t i = 0; i < v->len && esz; i++) {
                    char el[64];
                    snprintf(el, sizeof el, "[%u]", i);
                    ch |= draw_value(c, el, NULL, et ? et->id : t->elem_type, (uint8_t *)v->data + (size_t)esz * i);
                }
                c->where[wl] = 0;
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

static bool is_script_name(const KlyEditor *ed, const char *name) {
    kly_vec_foreach(char *, n, &ed->script_names) if (strcmp(*n, name) == 0) return true;
    return false;
}

/* "New Script...": a name, then scripts/<Name>.c from the template, built,
 * and added to the entity once it has loaded. True while it takes the
 * popup over. */
static bool new_script_menu(KlyEditor *ed, KlyEntity e) {
    if (!ed->new_script_mode) {
        /* a menu item closes its popup when clicked: this one turns the
         * popup into the name field instead */
        igPushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
        if (igMenuItem_Bool(KUI_ICON_PLUS " New Script...", NULL, false, ed->root[0] != 0)) {
            ed->new_script_mode = true;
            ed->new_script_focus = true;
            ed->new_script_error[0] = 0;
            snprintf(ed->new_script, sizeof ed->new_script, "NewScript");
        }
        igPopItemFlag();
        ed_kui_anchor("New Script...");
        return false;
    }
    igTextUnformatted("New script", NULL);
    igSetNextItemWidth(220);
    /* the name is typed straight away (its text selected); Enter creates */
    if (ed->new_script_focus || !igIsAnyItemActive()) igSetKeyboardFocusHere(0);
    ed->new_script_focus = false;
    bool enter = igInputText("##new_script", ed->new_script, sizeof ed->new_script, ImGuiInputTextFlags_EnterReturnsTrue,
                             NULL, NULL);
    ed_kui_anchor("new_script_name");
    igTextDisabled("scripts/%s.c", ed->new_script);
    bool create = kui_button("Create and Add") || enter;
    ed_kui_anchor("Create and Add");
    igSameLine(0, -1);
    if (kui_button("Cancel")) {
        ed->new_script_mode = false;
        igCloseCurrentPopup();
        return true;
    }
    if (create) {
        if (kly_editor_new_script(ed, ed->new_script, e, ed->new_script_error, sizeof ed->new_script_error)) {
            ed->new_script_mode = false;
            igCloseCurrentPopup();
        }
    }
    if (ed->new_script_error[0]) igTextColored((ImVec4){ 1.0f, 0.45f, 0.4f, 1.0f }, "%s", ed->new_script_error);
    return true;
}

/* What Add Component starts a component with, where zero isn't a useful
 * start (zero stays the value of a field a file leaves out, so the
 * component's own default can't change): a rigid body falls with gravity
 * and may sleep. NULL: zeroed. */
static const void *added_value(KlyId id) {
    static KlyRigidBody body;
    if (id == KLY_ID(KlyRigidBody)) {
        body = (KlyRigidBody){ .gravity_factor = 1.0f, .allow_sleeping = true };
        return &body;
    }
    /* a 10 x 10 m pool 2 m deep (its look and density at their defaults) */
    static KlyWater water;
    if (id == KLY_ID(KlyWater)) {
        water = (KlyWater){ .half_extents = kly_v3(5, 1, 5) };
        return &water;
    }
    /* a sound at full volume that starts with the game, heard from 1 m
     * out to 30 m */
    static KlySoundEmitter emitter;
    if (id == KLY_ID(KlySoundEmitter)) {
        emitter = (KlySoundEmitter){ .volume = 1.0f, .pitch = 1.0f, .autoplay = true, .spatial = true,
                                     .min_distance = 1.0f, .max_distance = 30.0f };
        return &emitter;
    }
    return NULL;
}

/* Add Component's search: the text in a name, upper and lower case alike. */
static bool name_matches(const char *name, const char *search) {
    if (!search[0]) return true;
    for (const char *h = name; *h; h++) {
        const char *a = h, *b = search;
        while (*a && *b && ((*a | 32) == (*b | 32))) a++, b++;
        if (!*b) return true;
    }
    return false;
}

static void add_component_menu(KlyEditor *ed, KlyEntity e) {
    static char search[64];
    bool clicked = kui_button(KUI_ICON_PLUS " Add Component");
    ed_kui_anchor("inspector.add_component");
    if (!clicked) {
        if (!igIsPopupOpen_Str("add_component", 0)) return;
    } else {
        igOpenPopup_Str("add_component", 0);
    }
    if (igBeginPopup("add_component", 0)) {
        if (igIsWindowAppearing()) {
            ed->new_script_mode = false;
            kly_fs_list_free(&ed->script_names);
            if (ed->root[0]) kly_module_project_script_names(ed->root, &ed->script_names);
            search[0] = 0;
        }
        if (new_script_menu(ed, e)) {
            igEndPopup();
            return;
        }
        /* Search: filters both lists by the name shown or the type's name;
         * Enter adds the first match. */
        if (igIsWindowAppearing()) igSetKeyboardFocusHere(0);
        igSetNextItemWidth(260);
        bool enter = igInputTextWithHint("##add_search", KUI_ICON_SEARCH " Search components", search, sizeof search,
                                         ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
        ed_kui_anchor("inspector.add_component.search");
        bool any_match = false;
        /* the project's scripts first */
        bool any_script = false;
        kly_vec_foreach(char *, n, &ed->script_names) {
            KlyId id = kly_component_lookup(ed->ecs, *n);
            if (!id || kly_has_id(ed->ecs, e, id)) continue;
            char label[300], shown[128];
            ed_component_display_name(*n, shown, sizeof shown);
            if (!name_matches(shown, search) && !name_matches(*n, search)) continue;
            if (!any_script) igSeparatorText("Scripts");
            any_script = true;
            snprintf(label, sizeof label, KUI_ICON_CODE " %s##%s", shown, *n);
            bool first = enter && !any_match;
            any_match = true;
            if (igMenuItem_Bool(label, NULL, false, true) || first) {
                if (first) igCloseCurrentPopup();
                kly_undo_add_component(ed->undo, e, id, NULL);
                ed_zones_mark_dirty(ed, ed->zones.active);
            }
            ed_kui_anchor(*n);
        }
        if (any_script) igSeparatorText("Components");
        KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
        for (uint32_t i = 0; i < kly_types_count(reg); i++) {
            const KlyTypeDesc *t = kly_types_get(reg, (KlyTypeId)i);
            if (!t || t->kind != KLY_KIND_STRUCT || !t->size) continue;
            KlyId id = kly_component_lookup(ed->ecs, t->name);
            if (!id || kly_has_id(ed->ecs, e, id)) continue;
            if (is_script_name(ed, t->name)) continue;
            if (id == KLY_ID(KlyGuid) || id == KLY_ID(KlyName) || id == KLY_ID(KlySibling)) continue;
            if (id == kly_zone_raw_component(ed->ecs, false)) continue; /* kept zone data, not authored */
            char label[300], shown[128];
            ed_component_display_name(t->name, shown, sizeof shown);
            if (!name_matches(shown, search) && !name_matches(t->name, search)) continue;
            snprintf(label, sizeof label, "%s##%s", shown, t->name);
            bool first = enter && !any_match;
            any_match = true;
            if (igMenuItem_Bool(label, NULL, false, true) || first) {
                if (first) igCloseCurrentPopup();
                kly_undo_add_component(ed->undo, e, id, added_value(id));
                ed_zones_mark_dirty(ed, ed->zones.active);
            }
            ed_kui_anchor(t->name);
            if (strcmp(shown, t->name) != 0) kui_tooltip(t->name);
        }
        if (!any_match) kui_text_dim("No component matches \"%s\".", search);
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

/* A script component's source (scripts/<Name>.c), false for other components. */
static bool script_source(const KlyEditor *ed, const char *name, char *out, size_t cap) {
    if (!ed->root[0] || !name || !name[0] || !strncmp(name, "Kly", 3)) return false;
    snprintf(out, cap, "%s/scripts/%s.c", ed->root, name);
    return kly_fs_exists(out);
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
    ImVec2 head_min = igGetItemRectMin(), head_max = igGetItemRectMax();
    char src[700];
    if (script_source(ed, t->name, src, sizeof src)) {
        /* Edit Script: the source in the code editor */
        ImVec2 hmin = igGetItemRectMin(), hmax = igGetItemRectMax();
        const char *label = KUI_ICON_CODE " Edit Script";
        float bw = igCalcTextSize(label, NULL, false, -1).x + igGetStyle()->FramePadding.x * 2;
        igSameLine(hmax.x - hmin.x - bw - 4, -1);
        igPushStyleVar_Vec2(ImGuiStyleVar_FramePadding, ed_v2(igGetStyle()->FramePadding.x, 1));
        if (igSmallButton(label)) kly_editor_open_source(ed, src, 0);
        igPopStyleVar(1);
        char an[96];
        snprintf(an, sizeof an, "edit_script.%s", t->name);
        ed_kui_anchor(an);
        if (igIsItemHovered(0)) igSetTooltip("Open scripts/%s.c in the code editor", t->name);
    }
    if (!locked && ed_prefab_field_overridden(ed, e, t->name, NULL)) {
        /* overridden on a prefab instance: Revert (added: removes it) */
        ImVec2 hmin = head_min, hmax = head_max;
        const char *label = KUI_ICON_UNDO " Revert";
        float bw = igCalcTextSize(label, NULL, false, -1).x + igGetStyle()->FramePadding.x * 2;
        float right = 4;
        if (script_source(ed, t->name, src, sizeof src)) /* left of Edit Script */
            right += igCalcTextSize(KUI_ICON_CODE " Edit Script", NULL, false, -1).x + igGetStyle()->FramePadding.x * 2 + 4;
        igSameLine(hmax.x - hmin.x - bw - right, -1);
        igPushStyleVar_Vec2(ImGuiStyleVar_FramePadding, ed_v2(igGetStyle()->FramePadding.x, 1));
        if (igSmallButton(label)) ask_revert(e, t->name, NULL);
        igPopStyleVar(1);
        char an[96];
        snprintf(an, sizeof an, "inspector.revert.%s", t->name);
        ed_kui_anchor(an);
        if (igIsItemHovered(0)) igSetTooltip("Back to the prefab's %s", t->name);
    }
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
        if (id == KLY_ID(KlyPortal)) ed_portal_inspector(ed, e, locked); /* its link (ed_portals.c) */
        if (id == KLY_ID(KlyLightProbe)) ed_probe_inspector(ed, e, locked); /* fit, bake (ed_environment.c) */
    }
    igPopID();
}

/* ---- the live view (Play) ----
 *
 * While the game runs, the Inspector shows the game's components of the
 * selected entity (kly/editor_play.h): the values the play process sent
 * last, read-only; while it is paused, editable, each finished edit sent
 * to the game as a debug edit (the fields that changed). Values are kept
 * per component so an edit in progress isn't overwritten by a refresh. */

typedef struct LiveVal {
    uint64_t guid;
    char comp[64];
    KlyTypeId type;
    void *value, *base;    /* as shown / edited, and as the game last sent it */
    uint64_t text_hash;    /* of the text base was read from */
    uint64_t hold_frame;   /* no refresh before this frame (an edit in progress) */
} LiveVal;

static struct {
    const KlyEditor *ed;
    KlyVec(LiveVal) vals;
    bool scene; /* the Inspector shows the scene (editable, sent to the game) instead */
} g_live;

static void live_vals_free(void) {
    const KlyTypeRegistry *reg = g_live.ed && g_live.ed->ecs ? kly_ecs_types(g_live.ed->ecs) : NULL;
    kly_vec_foreach(LiveVal, v, &g_live.vals) {
        if (reg) {
            kly_value_fini(reg, v->type, v->value, 1);
            kly_value_fini(reg, v->type, v->base, 1);
        }
        kly_free(v->value);
        kly_free(v->base);
    }
    kly_vec_free(&g_live.vals);
    g_live.ed = NULL;
}

void ed_inspector_live_free(KlyEditor *ed) {
    if (g_live.ed == ed || !g_live.ed) live_vals_free();
}

static LiveVal *live_val(KlyEditor *ed, uint64_t guid, const KlyTypeDesc *t) {
    if (g_live.ed != ed) live_vals_free();
    g_live.ed = ed;
    kly_vec_foreach(LiveVal, v, &g_live.vals) if (v->guid == guid && v->type == t->id && !strcmp(v->comp, t->name)) return v;
    const KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    LiveVal v = { .guid = guid, .type = t->id };
    snprintf(v.comp, sizeof v.comp, "%s", t->name);
    v.value = kly_alloc(KLY_MAX(t->size, 16u));
    v.base = kly_alloc(KLY_MAX(t->size, 16u));
    kly_value_init(reg, t->id, v.value, 1);
    kly_value_init(reg, t->id, v.base, 1);
    kly_vec_push(&g_live.vals, v);
    return &g_live.vals.data[g_live.vals.len - 1];
}

/* The game's text of a component into base and value. */
static void live_take(KlyEditor *ed, LiveVal *v, const char *text) {
    const KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_kdl_parse(&doc, kly_str(text)) && doc.root.first_child) {
        kly_value_fini(reg, v->type, v->base, 1);
        kly_value_init(reg, v->type, v->base, 1);
        KlySerialCtx sc = kly_serial_ctx(reg);
        kly_serial_read_kdl(&sc, v->type, v->base, doc.root.first_child);
        kly_value_copy(reg, v->type, v->value, v->base, 1);
    }
    kly_kdl_free(&doc);
}

static void live_component(KlyEditor *ed, uint64_t guid, const char *name, bool paused) {
    const char *text = kly_editor_play_component_text(ed, guid, name);
    igPushID_Str(name);
    bool open = kui_component_header(name, KUI_ICON_EYE, NULL);
    char an[96];
    snprintf(an, sizeof an, "inspector.live.%s", name);
    ed_kui_anchor(an);
    KlyId id = kly_component_lookup(ed->ecs, name);
    const KlyTypeDesc *t = id ? kly_component_type(ed->ecs, id) : NULL;
    if (!open) {
    } else if (!text) {
        kui_text_dim("(waiting for the game)");
    } else if (!t) {
        kui_text_mono("%s", text); /* a type the editor doesn't have */
    } else if (t->size) {
        KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
        LiveVal *lv = live_val(ed, guid, t);
        uint64_t h = kly_hash_cstr(text);
        if (h != lv->text_hash && ed->frame_index >= lv->hold_frame && !igIsAnyItemActive()) {
            live_take(ed, lv, text);
            lv->text_hash = h;
        }
        DrawCtx c = { .ed = ed, .reg = reg, .comp_name = t->name, .watch_guid = guid, .all_read_only = !paused };
        if (kui_props_begin("live")) {
            c.changed = draw_struct_fields(&c, t, lv->value);
            kui_props_end();
        }
        if (c.changed || c.started) lv->hold_frame = ed->frame_index + 30;
        if (!paused) {
            if (!kly_value_equal(reg, t->id, lv->value, lv->base)) kly_value_copy(reg, t->id, lv->value, lv->base, 1);
        } else if ((c.finished || (c.changed && !igIsAnyItemActive())) && !kly_value_equal(reg, t->id, lv->value, lv->base)) {
            /* the fields that changed, as one recorded debug edit */
            KlySerialCtx sc = kly_serial_ctx(reg);
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "c");
            KlyStrBuf diff = { 0 };
            if (kly_serial_write_kdl(&sc, t->id, lv->value, lv->base, &doc, n)) kly_kdl_write(&doc.root, &diff);
            kly_kdl_free(&doc);
            if (diff.len && kly_editor_play_debug_edit(ed, guid, t->name, kly_sb_cstr(&diff))) {
                kly_value_copy(reg, t->id, lv->base, lv->value, 1);
                lv->hold_frame = ed->frame_index + 15; /* until the game's answer is in */
            }
            kly_sb_free(&diff);
        }
    }
    igPopID();
}

bool kly_editor_inspector_shows_game(const KlyEditor *ed) {
    KlyPlayState st = kly_editor_play_state(ed);
    return (st == KLY_PLAY_RUNNING || st == KLY_PLAY_PAUSED) && !g_live.scene;
}

void kly_editor_inspector_show_game(KlyEditor *ed, bool game) {
    (void)ed;
    g_live.scene = !game;
}

/* True when the live view drew the entity (the game is running and the
 * Inspector shows the game's values rather than the scene's). */
static bool live_view(KlyEditor *ed, KlyEntity e) {
    KlyPlayState st = kly_editor_play_state(ed);
    if (st != KLY_PLAY_RUNNING && st != KLY_PLAY_PAUSED) {
        if (g_live.vals.len) live_vals_free();
        return false;
    }
    /* which values: the game's (live) or the scene's (edits sent to the game) */
    if (kui_radio("Game", !g_live.scene)) g_live.scene = false;
    ed_kui_anchor("inspector.show_game");
    kui_tooltip("The game's values of this entity, refreshed four times a second; editable while paused");
    kui_same_line();
    if (kui_radio("Scene", g_live.scene)) g_live.scene = true;
    ed_kui_anchor("inspector.show_scene");
    kui_tooltip("The scene's values: edits change the scene and reach the running game");
    if (g_live.scene) return false;
    bool paused = st == KLY_PLAY_PAUSED;
    uint64_t guid = kly_entity_guid(ed->ecs, e);
    if (paused) kui_text_accent(KUI_ICON_PAUSE " Paused: the game's values. Edits go to the game (recorded), not the scene.");
    else kui_text_accent(KUI_ICON_PLAY " Playing: the game's values, read-only (pause to edit). Right click a field to watch it.");
    ed_kui_anchor("inspector.live");
    const char *names = guid ? kly_editor_play_component_text(ed, guid, "@components") : NULL;
    if (!names) {
        kui_text_dim("Reading the game...");
        return true;
    }
    if (!strcmp(names, "(missing)")) {
        kui_text_dim("This entity isn't in the game now (destroyed, or its zone isn't loaded).");
        return true;
    }
    for (const char *n = names; *n;) {
        const char *end = strchr(n, '\n');
        size_t len = end ? (size_t)(end - n) : strlen(n);
        char comp[64];
        if (len && len < sizeof comp) {
            memcpy(comp, n, len);
            comp[len] = 0;
            live_component(ed, guid, comp, paused);
        }
        n = end ? end + 1 : n + len;
    }
    return true;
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
    /* A pick ends with the selection it was armed for, or with Escape. */
    if (ed->ref_pick.kind && ((ed->ref_pick.entity != e && ed->ref_pick.entity != ED_REF_OWNER) ||
                              igIsKeyPressed_Bool(ImGuiKey_Escape, false)))
        ed_ref_pick_cancel(ed);
    if (ed->ref_pick.kind) kui_text_accent(KUI_ICON_CROSSHAIRS " %s", ed->ref_pick.kind == ED_PICK_ZONE ? "Click a zone on the Zone Map (Esc cancels)"
                                                                                            : "Click an entity in the viewport or the outliner (Esc cancels)");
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
    ed_kui_anchor_value("inspector.name", "%s", name);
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
        kui_prop_id("GUID", kly_entity_guid(ed->ecs, e));
        kui_prop_readonly("Zone", "%s", zid);
        KlyEntity parent = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
        if (parent) kui_prop_readonly("Parent", "%s", kly_entity_name(ed->ecs, parent) ? kly_entity_name(ed->ecs, parent) : "?");
        kui_props_end();
    }
    ed_prefab_inspector(ed, e, locked || kly_editor_inspector_shows_game(ed)); /* the game's values: read-only */
    if (locked) {
        kui_text_accent(KUI_ICON_LOCK " Locked: this entity belongs to zone %s.", zid);
        if (kui_button("Make this zone active")) {
            KlyEntity sel = e;
            kly_editor_set_active_zone(ed, kly_world_key(ed->zones.world), kly_world_zone_anchor(ed->zones.world, zone));
            ed->selected = sel;
            return;
        }
    }
    if (live_view(ed, e)) return; /* Play: the game's values */
    IdList ids = { 0 };
    kly_entity_each_id(ed->ecs, e, push_id, &ids);
    g_key_req.pending = false;
    kly_vec_foreach(KlyId, id, &ids.ids) {
        if (kly_id_is_pair(*id) || *id == KLY_ID(KlyGuid) || *id == KLY_ID(KlyName) || *id == KLY_ID(KlySibling)) continue;
        if (*id == kly_component_lookup(ed->ecs, "KlyPrefabLink")) continue; /* the prefab bar shows it */
        if (!kly_entity_alive(ed->ecs, e)) break;
        if (kly_has_id(ed->ecs, e, *id)) draw_component(ed, e, *id, locked);
    }
    kly_vec_free(&ids.ids);
    if (g_key_req.pending && kly_entity_alive(ed->ecs, g_key_req.e)) {
        g_key_req.pending = false;
        ed_anim_key_field(ed, g_key_req.e, g_key_req.comp, g_key_req.field);
    }
    if (g_revert_req.pending) {
        g_revert_req.pending = false;
        if (kly_entity_alive(ed->ecs, g_revert_req.e))
            kly_editor_prefab_revert(ed, g_revert_req.e, g_revert_req.comp, g_revert_req.field[0] ? g_revert_req.field : NULL);
    }
    igSpacing();
    if (!locked && kly_entity_alive(ed->ecs, e)) add_component_menu(ed, e);
}
