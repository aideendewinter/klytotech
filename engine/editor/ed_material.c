/* Klytotech editor — the Material panel: material instances (.kmat).
 *
 * A material names one shader graph and overrides some of its exposed
 * parameters by name (kly/material.h). The panel opens one material at a
 * time and shows every parameter of its graph, grouped like the graph's
 * Parameters section: the material's value where it overrides one (with a
 * reset button), else the graph's default; colours, vectors, scalars and
 * booleans as widgets, textures as an image picker with thumbnails.
 *
 * The graph's parameter table comes from the open graph when it is the one
 * being edited in the Graph panel (live), else from the scene library's
 * cooked data, else from generating the .kgraph on disk. A preview sphere
 * (plane, cube) draws the graph's compiled shader with the material's
 * values (material preview slot 1), and every change is pushed into the
 * viewport's scene library at once, so meshes using the material update
 * while a slider is dragged.
 *
 * Writing. A finished edit (a drag ends, a value is typed, a reset) is one
 * undo step that holds the file's text before and after, and writes the
 * .kmat at once (canonical text, kly_material_file_write); undo and redo
 * write it back. The asset database recooks it like any changed asset.
 * A change on disk from outside is read back while the material has no
 * gesture in progress.
 *
 * New material: from a shader graph (no overrides) or from another
 * material (its graph and overrides copied: a variant to tune).
 *
 * UI anchors: material.new, material.new.from, material.new.create,
 * material.open, material.graph, material.edit_graph, material.preview,
 * material.shape.<n>, material.param.<name>, material.reset.<name>. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_shader.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/render_assets.h"
#include "kly/shader_graph.h"

#include <stdio.h>

#define MAT_PREVIEW_SLOT 1u

struct EdMaterial {
    uint64_t guid;               /* the open material (0 = none) */
    char rel[256];               /* its path under assets/ */
    KlyMaterialFile file;        /* as edited (written after every finished edit) */
    uint64_t disk_hash;          /* the file's bytes as last written or read */
    uint64_t check_frame;
    /* the graph's parameter table when no live or cooked one is at hand */
    uint64_t gen_graph, gen_hash;
    KlyShaderGraphOutput gen;
    bool gen_ok;
    /* a gesture in progress: the text before it */
    char *before;
    const char *before_label;
    /* preview */
    uint32_t shape;
    float yaw;
    /* New material */
    uint64_t new_from;
    char new_name[128];
    char status[200];
};

static EdMaterial *st(KlyEditor *ed) {
    if (!ed->material) ed->material = KLY_NEW(EdMaterial);
    return ed->material;
}

void ed_material_free(KlyEditor *ed) {
    EdMaterial *m = ed->material;
    if (!m) return;
    kly_material_file_free(&m->file);
    kly_shader_graph_output_free(&m->gen);
    kly_free(m->before);
    kly_free(m);
    ed->material = NULL;
}

void ed_material_close(KlyEditor *ed) {
    EdMaterial *m = ed->material;
    if (!m) return;
    kly_free(m->before);
    m->before = NULL;
    kly_material_file_free(&m->file);
    m->guid = 0;
    m->rel[0] = 0;
}

/* ---- files ---- */

static bool abs_of(KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    if (!ed->project || !rel || !rel[0]) return false;
    kly_sb_clear(out);
    KlyStrBuf a = { 0 };
    kly_path_join(&a, ed->root, "assets");
    kly_path_join(out, kly_sb_cstr(&a), rel);
    kly_sb_free(&a);
    return true;
}

static bool rel_of(KlyEditor *ed, uint64_t guid, char *out, size_t cap) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!db || !guid || !kly_assets_info(db, guid, &info) || (int)info.type != kly_shader_graph_material_type()) return false;
    snprintf(out, cap, "%s", info.path);
    return true;
}

static char *file_text(const KlyMaterialFile *f) {
    KlyStrBuf t = { 0 };
    kly_material_file_write(f, &t);
    char *s = kly_strdup(kly_sb_cstr(&t));
    kly_sb_free(&t);
    return s;
}

static uint64_t text_hash(const char *s, size_t n) { return kly_hash_bytes(s, n, 0x6b6d6174ull) | 1u; }

/* Writes text to a material's file and makes it the editor's view of it:
 * the open document (when it is that material) and the viewport's scene
 * library. */
static bool put_text(KlyEditor *ed, uint64_t guid, const char *rel, const char *text) {
    KlyStrBuf full = { 0 };
    bool ok = abs_of(ed, rel, &full), blocked = false;
    if (ok) ok = ed_files_write(ed, kly_sb_cstr(&full), text, strlen(text), &blocked);
    if (blocked) ed_toast(ed, "%s changed on disk: resolve the prompt first", rel);
    kly_sb_free(&full);
    KlyMaterialFile f;
    kly_material_file_init(&f);
    if (kly_material_file_read(&f, kly_str(text), NULL)) {
        EdSceneGpu *sg = ed->gpu ? ed_gpu_scene(ed->gpu) : NULL;
        if (sg) ed_scene_gpu_material_file(sg, guid, &f);
        EdMaterial *m = ed->material;
        if (m && m->guid == guid) {
            kly_material_file_free(&m->file);
            m->file = f;
            f = (KlyMaterialFile){ 0 };
            m->disk_hash = text_hash(text, strlen(text));
        }
    }
    kly_material_file_free(&f);
    return ok;
}

/* ---- undo: the file's text before and after ---- */

typedef struct MatCmd {
    KlyEditor *ed;
    uint64_t guid;
    char rel[256];
    char *before, *after;
} MatCmd;

static void mat_undo(void *d) {
    MatCmd *c = d;
    put_text(c->ed, c->guid, c->rel, c->before);
}
static void mat_redo(void *d) {
    MatCmd *c = d;
    put_text(c->ed, c->guid, c->rel, c->after);
}
static void mat_free(void *d) {
    MatCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

/* A finished edit of the open material: written, and one undo step. */
static void commit(KlyEditor *ed, char *before, const char *label) {
    EdMaterial *m = st(ed);
    char *after = file_text(&m->file);
    if (!before || !strcmp(before, after)) {
        kly_free(before);
        kly_free(after);
        return;
    }
    put_text(ed, m->guid, m->rel, after);
    MatCmd *c = KLY_NEW(MatCmd);
    c->ed = ed;
    c->guid = m->guid;
    snprintf(c->rel, sizeof c->rel, "%s", m->rel);
    c->before = before;
    c->after = after;
    if (ed->undo) kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = mat_redo, .undo = mat_undo, .free = mat_free, .data = c });
    else mat_free(c);
}

/* Live: the viewport takes the values during a gesture, before the write. */
static void push_live(KlyEditor *ed) {
    EdMaterial *m = st(ed);
    EdSceneGpu *sg = ed->gpu ? ed_gpu_scene(ed->gpu) : NULL;
    if (sg && m->guid) ed_scene_gpu_material_file(sg, m->guid, &m->file);
}

/* ---- opening ---- */

static bool load(KlyEditor *ed, uint64_t guid) {
    EdMaterial *m = st(ed);
    char rel[256];
    if (!rel_of(ed, guid, rel, sizeof rel)) return false;
    KlyStrBuf full = { 0 };
    abs_of(ed, rel, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    KlyMaterialFile f;
    kly_material_file_init(&f);
    KlyStrBuf err = { 0 };
    bool ok = text && kly_material_file_read(&f, (KlyStr){ text, n }, &err);
    if (!ok) {
        snprintf(m->status, sizeof m->status, "Could not read %s: %s", rel, err.len ? kly_sb_cstr(&err) : "no such file");
        kly_material_file_free(&f);
    } else {
        kly_free(m->before);
        m->before = NULL;
        kly_material_file_free(&m->file);
        m->file = f;
        m->guid = guid;
        snprintf(m->rel, sizeof m->rel, "%s", rel);
        m->disk_hash = text_hash(text, n);
        m->status[0] = 0;
    }
    kly_sb_free(&err);
    kly_free(text);
    return ok;
}

bool kly_editor_material_open(KlyEditor *ed, uint64_t material) {
    if (!load(ed, material)) return false;
    EdPanel *p = ed_find_panel(ed, "Material");
    if (p) {
        p->open = true;
        p->focus = 3;
    }
    return true;
}

uint64_t kly_editor_material_current(const KlyEditor *ed) { return ed->material ? ed->material->guid : 0; }

/* A change on disk (another tool, a checkout): read back between gestures. */
static void watch_disk(KlyEditor *ed) {
    EdMaterial *m = ed->material;
    if (!m || !m->guid || m->before || ed->frame_index - m->check_frame < 60) return;
    m->check_frame = ed->frame_index;
    KlyStrBuf full = { 0 };
    abs_of(ed, m->rel, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    if (!text) { /* moved or deleted: follow the GUID */
        char rel[256];
        if (rel_of(ed, m->guid, rel, sizeof rel) && strcmp(rel, m->rel) != 0) load(ed, m->guid);
        return;
    }
    if (text_hash(text, n) != m->disk_hash) load(ed, m->guid);
    kly_free(text);
}

/* ---- the graph's parameter table ---- */

static const KlyMaterialShaderData *shader_of(KlyEditor *ed, uint64_t graph) {
    EdMaterial *m = st(ed);
    if (!graph) return NULL;
    uint64_t live_key = 0;
    const KlyMaterialShaderData *live = ed_shader_live_data(ed, &live_key);
    if (live && live_key == graph) return live;
    const KlyMaterialShaderData *cooked = ed->gpu ? ed_scene_gpu_shader(ed_gpu_scene(ed->gpu), graph) : NULL;
    if (cooked && cooked->param_count) return cooked;
    /* generate the .kgraph on disk (its parameters; no compile) */
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!db || !kly_assets_info(db, graph, &info)) return cooked;
    KlyStrBuf full = { 0 };
    abs_of(ed, info.path, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    uint64_t h = text ? kly_hash_bytes(text, n, graph) : 0;
    if (h && (h != m->gen_hash || graph != m->gen_graph)) {
        kly_shader_graph_output_free(&m->gen);
        m->gen_ok = false;
        KlyGraph *g = kly_graph_load(ed->graphs, (KlyStr){ text, n }, NULL);
        if (g) {
            kly_shader_graph_generate(g, &m->gen);
            m->gen_ok = true; /* the parameter table is filled even when generation fails */
            kly_graph_destroy(g);
        }
        m->gen_hash = h;
        m->gen_graph = graph;
    }
    kly_free(text);
    if (m->gen_ok && m->gen_graph == graph) return &m->gen.data;
    return cooked;
}

bool kly_editor_material_value(KlyEditor *ed, uint64_t material, const char *name, float out[4], uint64_t *texture,
                               bool *overridden) {
    if (kly_editor_material_current(ed) != material && !load(ed, material)) return false;
    EdMaterial *m = st(ed);
    const KlyMaterialValue *v = kly_material_file_get(&m->file, name);
    if (overridden) *overridden = v != NULL;
    const KlyMaterialShaderData *sh = shader_of(ed, m->file.shader);
    float tmp[4] = { 0 };
    uint64_t tex = 0;
    bool ok = sh && kly_material_param_value(sh, &m->file, name, tmp, &tex);
    if (!ok && v) { /* not a parameter of the graph (any more): the file's value */
        memcpy(tmp, v->value, sizeof tmp);
        tex = v->texture;
        ok = true;
    }
    if (out) memcpy(out, tmp, sizeof tmp);
    if (texture) *texture = tex;
    return ok;
}

/* ---- edits through the API (each one undo step) ---- */

static bool begin_api(KlyEditor *ed, uint64_t material, char **before) {
    if (kly_editor_material_current(ed) != material && !load(ed, material)) return false;
    EdMaterial *m = st(ed);
    if (m->before) commit(ed, m->before, m->before_label), m->before = NULL; /* a gesture in progress ends */
    *before = file_text(&m->file);
    return true;
}

bool kly_editor_material_set(KlyEditor *ed, uint64_t material, const char *name, const float *v, uint32_t count) {
    char *before;
    if (!name || !name[0] || !begin_api(ed, material, &before)) return false;
    kly_material_file_set(&st(ed)->file, name, v, count);
    commit(ed, before, "Material parameter");
    return true;
}

bool kly_editor_material_set_texture(KlyEditor *ed, uint64_t material, const char *name, uint64_t image) {
    char *before;
    if (!name || !name[0] || !begin_api(ed, material, &before)) return false;
    kly_material_file_set_texture(&st(ed)->file, name, image);
    commit(ed, before, "Material texture");
    return true;
}

bool kly_editor_material_reset(KlyEditor *ed, uint64_t material, const char *name) {
    char *before;
    if (!name || !begin_api(ed, material, &before)) return false;
    bool had = kly_material_file_remove(&st(ed)->file, name);
    commit(ed, before, "Reset material parameter");
    return had;
}

bool kly_editor_material_set_shader(KlyEditor *ed, uint64_t material, uint64_t graph) {
    char *before;
    if (!graph || !begin_api(ed, material, &before)) return false;
    st(ed)->file.shader = graph;
    commit(ed, before, "Material shader graph");
    return true;
}

/* ---- New material ---- */

static bool is_graph(KlyEditor *ed, uint64_t guid) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    return db && kly_assets_info(db, guid, &info) && kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kgraph");
}

uint64_t kly_editor_material_create(KlyEditor *ed, const char *rel_path, uint64_t from) {
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!db || !rel_path || !rel_path[0] || !from) return 0;
    KlyMaterialFile f;
    kly_material_file_init(&f);
    char src_rel[256];
    if (is_graph(ed, from)) {
        f.shader = from;
    } else if (rel_of(ed, from, src_rel, sizeof src_rel)) { /* a variant of a material */
        KlyStrBuf full = { 0 };
        abs_of(ed, src_rel, &full);
        size_t n = 0;
        char *text = kly_fs_read(kly_sb_cstr(&full), &n);
        kly_sb_free(&full);
        bool ok = text && kly_material_file_read(&f, (KlyStr){ text, n }, NULL);
        kly_free(text);
        if (!ok) {
            kly_material_file_free(&f);
            return 0;
        }
    } else {
        kly_material_file_free(&f);
        return 0;
    }
    KlyStrBuf full = { 0 }, text = { 0 }, dir = { 0 };
    abs_of(ed, rel_path, &full);
    bool ok = !kly_fs_exists(kly_sb_cstr(&full));
    if (ok) {
        kly_material_file_write(&f, &text);
        kly_sb_append(&dir, kly_path_dirname(kly_sb_str(&full)));
        kly_fs_mkdirs(kly_sb_cstr(&dir));
        ok = kly_fs_write(kly_sb_cstr(&full), text.data, text.len);
        if (ok) ed_files_synced(ed, kly_sb_cstr(&full));
    }
    kly_sb_free(&full);
    kly_sb_free(&text);
    kly_sb_free(&dir);
    kly_material_file_free(&f);
    if (!ok) return 0;
    kly_assets_scan(db);
    ed_shader_files_changed(ed);
    uint64_t guid = kly_assets_find(db, rel_path);
    if (guid) kly_editor_material_open(ed, guid);
    return guid;
}

/* The first free materials/<stem>[_N].kmat. */
static void free_name(KlyEditor *ed, const char *stem, char *out, size_t cap) {
    for (uint32_t i = 0; i < 1000; i++) {
        snprintf(out, cap, i ? "materials/%s_%u.kmat" : "materials/%s.kmat", stem, i);
        KlyStrBuf full = { 0 };
        abs_of(ed, out, &full);
        bool taken = kly_fs_exists(kly_sb_cstr(&full));
        kly_sb_free(&full);
        if (!taken) return;
    }
}

/* ---- pickers ---- */

typedef struct AssetList {
    KlyEditor *ed;
    KlyVec(uint64_t) ids;
    KlyVec(char *) names;
    KlyVec(uint64_t) keys;  /* cook keys (thumbnails) */
    uint32_t thumb_kind;    /* ed_gpu_thumbnail kind, 0 = none */
} AssetList;

static uint32_t al_count(void *u) { return ((AssetList *)u)->ids.len; }
static const char *al_name(void *u, uint32_t i) { return ((AssetList *)u)->names.data[i]; }
static uint64_t al_id(void *u, uint32_t i) { return ((AssetList *)u)->ids.data[i]; }
static uint64_t al_thumb(void *u, uint32_t i) {
    AssetList *a = u;
    return a->ed->gpu && a->thumb_kind ? ed_gpu_thumbnail(a->ed->gpu, a->ids.data[i], a->keys.data[i], a->thumb_kind) : 0;
}

static void al_free(AssetList *a) {
    kly_vec_foreach(char *, n, &a->names) kly_free(*n);
    kly_vec_free(&a->names);
    kly_vec_free(&a->ids);
    kly_vec_free(&a->keys);
}

/* kinds: "kmat", "image", "graph" (shader graphs), "source" (graphs and materials) */
static void al_fill(KlyEditor *ed, AssetList *a, const char *kind) {
    *a = (AssetList){ .ed = ed };
    KlyAssetDb *db = kly_editor_assets(ed);
    int mat_type = kly_shader_graph_material_type();
    bool image = !strcmp(kind, "image"), kmat = !strcmp(kind, "kmat"), graph = !strcmp(kind, "graph"),
         source = !strcmp(kind, "source");
    a->thumb_kind = image ? 2u : kmat ? 3u : 0u;
    for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        bool is_mat = (int)info.type == mat_type;
        bool is_graph = kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kgraph") && ed_shader_is_shader_file(ed, info.path);
        bool fits = image ? info.type == KLY_ASSET_IMAGE : kmat ? is_mat : graph ? is_graph : source ? is_graph || is_mat : false;
        if (!fits) continue;
        kly_vec_push(&a->ids, info.ref);
        kly_vec_push(&a->keys, info.cook_key);
        char nm[300];
        snprintf(nm, sizeof nm, "%s%s", source ? (is_mat ? "material: " : "graph: ") : "", info.path);
        kly_vec_push(&a->names, kly_strdup(nm));
    }
}

bool ed_material_picker(KlyEditor *ed, const char *label, const char *kind, uint64_t *guid) {
    AssetList a;
    al_fill(ed, &a, kind);
    KuiPickSource src = { al_count, al_name, al_id, &a, a.thumb_kind ? al_thumb : NULL };
    bool ch = kui_prop_asset(label, guid, &src);
    al_free(&a);
    return ch;
}

/* A material slot outside the ECS (tile pieces, terrain layers, foliage
 * types, ...): the picker of the project's materials with thumbnails, a
 * drop target for materials dragged from the Assets panel, and Edit (opens
 * the Material panel on it). Inside a kui_props table; true when changed. */
bool ed_material_slot_field(KlyEditor *ed, const char *scope, const char *label, uint64_t *guid) {
    char an[300];
    igPushID_Str(scope);
    float bw = igGetFrameHeight();
    kui_prop_label(label, NULL);
    igSetNextItemWidth(-(bw + 6));
    bool ch = ed_material_picker(ed, NULL, "kmat", guid);
    snprintf(an, sizeof an, "material.slot.%s.%s", scope, label);
    ed_kui_anchor(an);
    if (igBeginDragDropTarget()) {
        const ImGuiPayload *pl = igAcceptDragDropPayload("KLY_ASSET", 0);
        if (pl && pl->Delivery && pl->DataSize == (int)sizeof(uint64_t)) {
            uint64_t g;
            memcpy(&g, pl->Data, sizeof g);
            char rel[256];
            if (rel_of(ed, g, rel, sizeof rel)) {
                ch |= *guid != g;
                *guid = g;
            } else {
                ed_toast(ed, "Only materials (.kmat) fit %s", label);
            }
        }
        igEndDragDropTarget();
    }
    ed_material_edit_button(ed, scope, label, *guid);
    igPopID();
    return ch;
}

/* The pencil after a material field: opens the material in the panel. */
void ed_material_edit_button(KlyEditor *ed, const char *scope, const char *label, uint64_t guid) {
    igSameLine(0, 4);
    igBeginDisabled(guid == 0);
    if (igSmallButton(KUI_ICON_PEN "##editmat")) kly_editor_material_open(ed, guid);
    igEndDisabled();
    if (igIsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) igSetTooltip("Edit this material (Material panel)");
    char an[300];
    snprintf(an, sizeof an, "material.edit.%s.%s", scope, label);
    ed_kui_anchor(an);
}

/* ---- panel ---- */

/* A finished gesture (nothing active any more): one undo step. */
static void gesture_end(KlyEditor *ed) {
    EdMaterial *m = st(ed);
    if (m->before && !igIsAnyItemActive()) {
        char *b = m->before;
        m->before = NULL;
        commit(ed, b, m->before_label);
    }
}

static void param_rows(KlyEditor *ed, EdMaterial *m, const KlyMaterialShaderData *sh) {
    /* the file before this frame's change, for the gesture that may start */
    char *pre = m->before ? NULL : file_text(&m->file);
    const char *group = NULL;
    bool open = false;
    for (uint32_t i = 0; i < sh->param_count; i++) {
        const KlyMaterialParam *p = &sh->params[i];
        if (!group || strcmp(group, p->group) != 0) {
            if (open) kui_props_end();
            group = p->group;
            kui_text_accent("%s", group[0] ? group : "Parameters");
            char id[64];
            snprintf(id, sizeof id, "matparams.%s", group);
            open = kui_props_begin(id);
        }
        if (!open) continue;
        igPushID_Str(p->name);
        const KlyMaterialValue *ov = kly_material_file_get(&m->file, p->name);
        float v[4];
        uint64_t tex = 0;
        kly_material_param_value(sh, &m->file, p->name, v, &tex);
        char label[64];
        snprintf(label, sizeof label, "%s%s", p->name, ov ? " *" : "");
        bool changed = false;
        switch (p->type) {
        case KLY_MPARAM_COLOR: changed = kui_prop_color(label, v, true); break;
        case KLY_MPARAM_VECTOR: changed = kui_prop_vec(label, v, 4, 0.01f, 0, 0, NULL); break;
        case KLY_MPARAM_BOOL: {
            bool b = v[0] != 0;
            if ((changed = kui_prop_bool(label, &b))) v[0] = b ? 1.0f : 0.0f;
            break;
        }
        case KLY_MPARAM_TEXTURE: changed = ed_material_picker(ed, label, "image", &tex); break;
        default: {
            double d = v[0];
            double lo = p->min, hi = p->max;
            if ((changed = kui_prop_float(label, &d, lo < hi ? (hi - lo) / 200.0 : 0.01, lo, hi, NULL))) v[0] = (float)d;
            break;
        }
        }
        char an[96];
        snprintf(an, sizeof an, "material.param.%s", p->name);
        ed_kui_anchor(an);
        if ((changed || kui_edit_started()) && !m->before && pre) {
            m->before = pre;
            pre = NULL;
            m->before_label = p->type == KLY_MPARAM_TEXTURE ? "Material texture" : "Material parameter";
        }
        if (changed) {
            if (p->type == KLY_MPARAM_TEXTURE) kly_material_file_set_texture(&m->file, p->name, tex);
            else kly_material_file_set(&m->file, p->name, v, kly_material_param_words(p->type) > 1 ? 4u : 1u);
            push_live(ed);
        }
        /* reset to the graph's default */
        if (ov) {
            igSameLine(0, 4);
            if (igSmallButton(KUI_ICON_UNDO "##reset")) {
                gesture_end(ed);
                kly_editor_material_reset(ed, m->guid, p->name);
            }
            if (igIsItemHovered(0)) igSetTooltip("Use the graph's default");
            snprintf(an, sizeof an, "material.reset.%s", p->name);
            ed_kui_anchor(an);
        }
        igPopID();
    }
    if (open) kui_props_end();
    kly_free(pre);
    gesture_end(ed);
}

static void new_material_ui(KlyEditor *ed, EdMaterial *m) {
    if (kui_button(KUI_ICON_PLUS " New material")) {
        m->new_from = m->guid ? m->guid : 0;
        snprintf(m->new_name, sizeof m->new_name, "%s", "");
        igOpenPopup_Str("material_new", 0);
    }
    ed_kui_anchor("material.new");
    if (!igBeginPopup("material_new", 0)) return;
    kui_text_dim("From a shader graph, or from a material (a variant: its overrides are copied).");
    if (kui_props_begin("matnew")) {
        ed_material_picker(ed, "From", "source", &m->new_from);
        ed_kui_anchor("material.new.from");
        kui_prop_text("Name", m->new_name, sizeof m->new_name);
        ed_kui_anchor("material.new.name");
        kui_props_end();
    }
    igBeginDisabled(m->new_from == 0);
    if (kui_button_primary("Create")) {
        char stem[128], rel[200];
        KlyAssetDb *db = kly_editor_assets(ed);
        KlyAssetInfo info;
        if (m->new_name[0]) snprintf(stem, sizeof stem, "%s", m->new_name);
        else if (db && kly_assets_info(db, m->new_from, &info)) snprintf(stem, sizeof stem, "%.*s", KLY_STR_ARG(kly_path_stem(kly_path_filename(kly_str(info.path)))));
        else snprintf(stem, sizeof stem, "material");
        free_name(ed, stem, rel, sizeof rel);
        if (kly_editor_material_create(ed, rel, m->new_from)) ed_toast(ed, "Created %s: drag it onto a mesh in the viewport", rel);
        else ed_toast(ed, "Could not create %s", rel);
        igCloseCurrentPopup();
    }
    igEndDisabled();
    ed_kui_anchor("material.new.create");
    igEndPopup();
}

void ed_material_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdMaterial *m = st(ed);
    if (!ed->project) {
        kui_text_dim("Open a project to edit its materials.");
        return;
    }
    watch_disk(ed);
    new_material_ui(ed, m);
    kui_same_line();
    uint64_t pick = m->guid;
    igSetNextItemWidth(-1);
    if (ed_material_picker(ed, NULL, "kmat", &pick) && pick) kly_editor_material_open(ed, pick);
    ed_kui_anchor("material.open");
    if (m->status[0]) kui_text_error("%s", m->status);
    if (!m->guid) {
        kui_separator();
        kui_text_dim("Pick a material above, or Edit one from a mesh's material field.");
        return;
    }
    kui_separator();
    kui_heading(m->rel);
    char guid[32];
    snprintf(guid, sizeof guid, "%llu", (unsigned long long)m->guid);
    if (kui_props_begin("matfile")) {
        kui_prop_readonly("GUID", "%s", guid);
        uint64_t graph = m->file.shader;
        if (ed_material_picker(ed, "Shader graph", "graph", &graph) && graph) kly_editor_material_set_shader(ed, m->guid, graph);
        ed_kui_anchor("material.graph");
        kui_props_end();
    }
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo ginfo;
    bool have_graph = db && kly_assets_info(db, m->file.shader, &ginfo);
    igBeginDisabled(!have_graph);
    if (kui_button(KUI_ICON_GRAPH " Edit graph") && have_graph) kly_editor_shader_graph_open(ed, ginfo.path);
    igEndDisabled();
    ed_kui_anchor("material.edit_graph");
    const KlyMaterialShaderData *sh = shader_of(ed, m->file.shader);
    /* preview */
    kui_separator();
    static const char *shapes[3] = { "Sphere", "Plane", "Cube" };
    for (uint32_t i = 0; i < 3; i++) {
        if (i) kui_same_line();
        if (kui_radio(shapes[i], m->shape == i)) m->shape = i;
        char an[48];
        snprintf(an, sizeof an, "material.shape.%u", i);
        ed_kui_anchor(an);
    }
    m->yaw += 0.01f;
    uint64_t tex = ed->gpu && sh ? ed_gpu_material_preview_in(ed->gpu, MAT_PREVIEW_SLOT, m->file.shader, sh, &m->file, m->shape,
                                                               m->yaw, 0)
                                 : 0;
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(160, 160), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        /* the image is drawn by the GPU after this frame's panels (and its
         * mesh uploads first): a placeholder until it is ready */
        ImVec2 p = igGetCursorScreenPos();
        igDummy(ed_v2(160, 160));
        ImDrawList *dl = igGetWindowDrawList();
        ImDrawList_AddRectFilled(dl, p, ed_v2(p.x + 160, p.y + 160), ed_rgba(0x2a2f38ffu), 0, 0);
        const char *msg = !sh ? "No shader" : ed->gpu ? "Rendering preview..." : "No preview (no GPU)";
        ImDrawList_AddText_Vec2(dl, ed_v2(p.x + 10, p.y + 72), ed_rgba(0x9098a8ffu), msg, NULL);
    }
    ed_kui_anchor("material.preview");
    if (igBeginDragDropSource(0)) { /* the material itself, onto a mesh */
        igSetDragDropPayload("KLY_ASSET", &m->guid, sizeof m->guid, 0);
        kui_text("%s", m->rel);
        kui_text_dim("Drop on a mesh in the viewport to give it this material");
        igEndDragDropSource();
    }
    /* parameters */
    kui_separator();
    if (!sh) {
        kui_text_dim("The shader graph isn't available (not cooked or not found).");
    } else if (!sh->param_count) {
        kui_text_dim("The graph exposes no parameters (add Parameter nodes to it).");
    } else {
        param_rows(ed, m, sh);
        kui_text_dim("* overrides the graph's default");
    }
    /* overrides of names the graph doesn't have (kept in the file) */
    bool head = false;
    kly_vec_foreach(KlyMaterialValue, v, &m->file.values) {
        if (sh && kly_material_shader_param(sh, v->name)) continue;
        if (!head) kui_text_dim("Not parameters of this graph (kept, unused):");
        head = true;
        kui_text_dim("  %s", v->name);
    }
}

/* What the Assets panel does on double-click of a .kmat. */
bool ed_material_open_path(KlyEditor *ed, const char *rel) {
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t g = db ? kly_assets_find(db, rel) : 0;
    return g && kly_editor_material_open(ed, g);
}
