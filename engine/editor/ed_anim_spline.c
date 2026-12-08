/* Klytotech editor — splines (.kspline): dolly tracks, follow paths.
 *
 * Every .kspline under assets/ is a document (KlySplineData, kly/anim.h).
 * New Spline writes assets/anim/<name>.kspline with its .kmeta (the file's
 * guid is the asset GUID, so pickers and the runtime agree) and opens it.
 * The open spline is edited in the viewport with "Edit points" on:
 *
 *   click a point          select it; drag to move it (in the plane facing
 *                          the camera, or onto the surface under the mouse
 *                          with "Snap to surfaces", plus the offset)
 *   drag a handle          bezier handles of the selected point (auto
 *                          handles become aligned when dragged)
 *   Ctrl + click           add a point after the selected one (or at the end)
 *   Shift + click          insert a point where the curve passes under the
 *                          mouse
 *   Delete / X             delete the selected point
 *
 * The Splines panel lists the splines and edits the open one: type
 * (polyline, Catmull-Rom, bezier), open / closed, and the selected point's
 * position, tilt, handle mode (auto, aligned, free) and handles as numbers;
 * Create Dolly Camera puts a dolly camera on it. Every edit is one undo step
 * (whole-spline snapshots; a drag re-applies to its snapshot). Each change
 * rebuilds the curve into the editor's animation library at once, so the
 * dolly tracks and camera previews (ed_anim_camera.c) and follow-path
 * constraints follow live. Splines are drawn in the viewport always (the
 * others dimmed). kly_editor_save writes the edited ones.
 *
 * UI anchors: spl.new, spl.name, spl.open.<file>, spl.edit, spl.type,
 * spl.closed, spl.snap, spl.point.<i> (viewport), spl.row.<i>, spl.pos,
 * spl.tilt, spl.handle, spl.in, spl.out, spl.add, spl.delete, spl.dolly. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/assets.h"
#include "kly/camera.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define PICK_PX 9.0f
#define CURVE_STEPS 16u

static const char *const type_labels[3] = { "Polyline", "Catmull-Rom", "Bezier" };
static const char *const handle_labels[KLY_SPLINE_HANDLE_COUNT] = { "Auto", "Aligned", "Free" };

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

/* ---- documents ---- */

static void publish(EdAnim *a, EdSplineDoc *d) {
    kly_anim_library_add_spline(a->lib, d->guid, kly_spline_data_build(&d->data));
}

static void load_dir(EdAnim *a, const char *dir, int depth) {
    KlyPathList names = { 0 };
    if (depth > 16 || !kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, nm, &names) {
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, *nm);
        size_t len = strlen(*nm);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            load_dir(a, kly_sb_cstr(&p), depth + 1);
        } else if (len > 8 && strcmp(*nm + len - 8, ".kspline") == 0) {
            EdSplineDoc d = { 0 };
            if (kly_spline_data_load(kly_sb_cstr(&p), &d.data)) {
                /* the library's id: the file's guid, else its .kmeta's */
                uint64_t g = d.data.guid;
                if (!g) {
                    KlyAssetDb *db = kly_editor_assets(a->ed);
                    const char *rel = kly_sb_cstr(&p) + strlen(a->ed->root) + strlen("/assets/");
                    g = db ? kly_assets_find(db, rel) : 0;
                }
                if (g && !ed_anim_spline_doc(a, g)) {
                    d.guid = g;
                    d.path = kly_strdup(kly_sb_cstr(&p));
                    kly_vec_push(&a->spl.docs, d);
                } else {
                    kly_spline_data_free(&d.data);
                }
            } else {
                kly_spline_data_free(&d.data);
            }
        }
        kly_sb_free(&p);
    }
    kly_fs_list_free(&names);
}

void ed_anim_spline_load(EdAnim *a) {
    a->spl.sel = -1;
    a->spl.show_all = true;
    a->spl.editing = true;
    snprintf(a->spl.new_name, sizeof a->spl.new_name, "dolly");
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, a->ed->root, "assets");
    load_dir(a, kly_sb_cstr(&dir), 0);
    kly_sb_free(&dir);
}

void ed_anim_spline_free(EdAnim *a) {
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
        kly_spline_data_free(&d->data);
        kly_free(d->path);
    }
    kly_vec_free(&a->spl.docs);
    if (a->spl.has_before) kly_spline_data_free(&a->spl.before);
    a->spl.has_before = false;
}

EdSplineDoc *ed_anim_spline_doc(EdAnim *a, uint64_t guid) {
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) if (d->guid == guid) return d;
    return NULL;
}

static EdSplineDoc *open_doc(EdAnim *a) { return a->spl.open ? ed_anim_spline_doc(a, a->spl.open) : NULL; }

bool ed_anim_spline_save(EdAnim *a) {
    bool ok = true;
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
        if (!d->dirty) continue;
        if (ed_files_blocked(a->ed, d->path)) {
            ok = false;
            continue;
        }
        if (kly_spline_data_save(&d->data, d->path)) {
            d->dirty = false;
            ed_files_synced(a->ed, d->path);
        } else {
            kly_log_error("editor: could not write %s", d->path);
            ok = false;
        }
    }
    return ok;
}

/* ---- undo ---- */

typedef struct SplCmd {
    EdAnim *a;
    uint64_t guid;
    KlySplineData d[2];
} SplCmd;

static void spl_apply(SplCmd *c, int side) {
    EdSplineDoc *d = ed_anim_spline_doc(c->a, c->guid);
    if (!d) return;
    kly_spline_data_free(&d->data);
    kly_spline_data_copy(&d->data, &c->d[side]);
    d->dirty = true;
    if (c->a->spl.sel >= (int32_t)d->data.points.len) c->a->spl.sel = (int32_t)d->data.points.len - 1;
    publish(c->a, d);
}
static void spl_undo(void *p) { spl_apply(p, 0); }
static void spl_redo(void *p) { spl_apply(p, 1); }
static void spl_cmd_free(void *p) {
    SplCmd *c = p;
    kly_spline_data_free(&c->d[0]);
    kly_spline_data_free(&c->d[1]);
    kly_free(c);
}

static void spl_begin(EdAnim *a, const char *label) {
    EdSplineDoc *d = open_doc(a);
    if (!d || a->spl.has_before) return;
    kly_spline_data_copy(&a->spl.before, &d->data);
    a->spl.has_before = true;
    snprintf(a->spl.before_label, sizeof a->spl.before_label, "%s", label);
}

static void spl_restore(EdAnim *a) {
    EdSplineDoc *d = open_doc(a);
    if (!d || !a->spl.has_before) return;
    kly_spline_data_free(&d->data);
    kly_spline_data_copy(&d->data, &a->spl.before);
}

/* After an edit inside a gesture: handles, the library. */
static void spl_changed(EdAnim *a) {
    EdSplineDoc *d = open_doc(a);
    if (!d) return;
    kly_spline_data_update(&d->data);
    publish(a, d);
}

static void spl_end(EdAnim *a) {
    if (!a->spl.has_before) return;
    a->spl.has_before = false;
    EdSplineDoc *d = open_doc(a);
    if (!d || kly_spline_data_equal(&d->data, &a->spl.before)) {
        kly_spline_data_free(&a->spl.before);
        return;
    }
    d->dirty = true;
    SplCmd *c = KLY_NEW(SplCmd);
    c->a = a;
    c->guid = d->guid;
    c->d[0] = a->spl.before; /* moved */
    kly_spline_data_copy(&c->d[1], &d->data);
    if (a->ed->undo)
        kly_undo_push(a->ed->undo, &(KlyUndoCommandDesc){ .label = a->spl.before_label, .redo = spl_redo, .undo = spl_undo,
                                                           .free = spl_cmd_free, .data = c });
    else spl_cmd_free(c);
}

/* ---- creating ---- */

static void sanitize(const char *name, char *out, size_t cap) {
    size_t n = 0;
    for (const char *c = name && name[0] ? name : "spline"; *c && n + 1 < cap; c++) {
        char ch = *c;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        out[n++] = ok ? ch : '_';
    }
    out[n] = 0;
}

bool ed_new_asset_path(KlyEditor *ed, const char *dir_rel, const char *name, const char *ext, KlyStrBuf *abs, KlyStrBuf *rel);
bool ed_new_asset_path(KlyEditor *ed, const char *dir_rel, const char *name, const char *ext, KlyStrBuf *abs, KlyStrBuf *rel) {
    char base[96];
    sanitize(name, base, sizeof base);
    for (int i = 1; i < 1000; i++) {
        kly_sb_clear(rel);
        if (i == 1) kly_sb_appendf(rel, "%s/%s.%s", dir_rel, base, ext);
        else kly_sb_appendf(rel, "%s/%s_%d.%s", dir_rel, base, i, ext);
        kly_sb_clear(abs);
        kly_sb_appendf(abs, "%s/assets/%s", ed->root, kly_sb_cstr(rel));
        if (!kly_fs_exists(kly_sb_cstr(abs))) return true;
    }
    return false;
}

/* Writes a new asset's .kmeta with the GUID its file names, so the asset
 * database adopts it rather than making one up. */
bool ed_write_kmeta(const char *abs_path, uint64_t guid);
bool ed_write_kmeta(const char *abs_path, uint64_t guid) {
    char text[128];
    int n = snprintf(text, sizeof text, "asset version=1 guid=%llu\nsettings\n", (unsigned long long)guid);
    KlyStrBuf p = { 0 };
    kly_sb_appendf(&p, "%s.kmeta", abs_path);
    bool ok = kly_fs_write(kly_sb_cstr(&p), text, (size_t)n);
    kly_sb_free(&p);
    return ok;
}

/* A fresh asset GUID no project asset uses. */
uint64_t ed_fresh_asset_guid(KlyEditor *ed);
uint64_t ed_fresh_asset_guid(KlyEditor *ed) {
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t g;
    do g = kly_guid_random(); // determinism: editor authoring GUID (asset identity, never simulation)
    while (!g || (db && kly_assets_by_guid(db, g)));
    return g;
}

static KlyVec3 cam_forward(const KlyEditor *ed) {
    const EdCamera *c = &ed->vp.cam;
    return kly_v3(-sinf(c->yaw) * cosf(c->pitch), sinf(c->pitch), -cosf(c->yaw) * cosf(c->pitch));
}

uint64_t kly_editor_spline_new(KlyEditor *ed, const char *name) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->project) return 0;
    KlyStrBuf abs = { 0 }, rel = { 0 };
    uint64_t guid = 0;
    if (ed_new_asset_path(ed, "anim", name, "kspline", &abs, &rel)) {
        EdSplineDoc d = { 0 };
        kly_spline_data_init(&d.data, KLY_SPLINE_CATMULL_ROM);
        d.data.guid = guid = ed_fresh_asset_guid(ed);
        /* two points ahead of the view, level with the camera */
        KlyVec3 f = cam_forward(ed);
        KlyVec3 flat = kly_v3_len2(kly_v3(f.x, 0, f.z)) > 1e-6f ? kly_v3_norm(kly_v3(f.x, 0, f.z)) : kly_v3(0, 0, -1);
        KlyVec3 c = kly_v3_add(ed->vp.cam.pos, kly_v3_scale(flat, 5.0f));
        KlyVec3 side = kly_v3(-flat.z, 0, flat.x);
        kly_vec_push(&d.data.points, ((KlySplinePoint){ .pos = kly_v3_sub(c, kly_v3_scale(side, 2.0f)) }));
        kly_vec_push(&d.data.points, ((KlySplinePoint){ .pos = kly_v3_add(c, kly_v3_scale(side, 2.0f)) }));
        kly_spline_data_update(&d.data);
        KlyStr dir = kly_path_dirname(kly_sb_str(&abs));
        char *ds = kly_strndup(dir.ptr, dir.len);
        kly_fs_mkdirs(ds);
        kly_free(ds);
        if (kly_spline_data_save(&d.data, kly_sb_cstr(&abs)) && ed_write_kmeta(kly_sb_cstr(&abs), guid)) {
            d.guid = guid;
            d.path = kly_strdup(kly_sb_cstr(&abs));
            kly_vec_push(&a->spl.docs, d);
            ed_files_synced(ed, d.path);
            publish(a, &kly_vec_last(&a->spl.docs));
            a->spl.open = guid;
            a->spl.sel = 1;
            a->spl.editing = true;
            kly_editor_assets_poll(ed); /* pickers see it now */
            snprintf(a->spl.status, sizeof a->spl.status, "Created %s", kly_sb_cstr(&rel));
            kly_editor_show_panel(ed, "Splines", true);
        } else {
            kly_spline_data_free(&d.data);
            guid = 0;
            snprintf(a->spl.status, sizeof a->spl.status, "Could not write %s", kly_sb_cstr(&rel));
        }
    }
    kly_sb_free(&abs);
    kly_sb_free(&rel);
    return guid;
}

bool kly_editor_spline_open(KlyEditor *ed, uint64_t guid) {
    EdAnim *a = ed_anim(ed);
    if (!a || (guid && !ed_anim_spline_doc(a, guid))) return false;
    if (a->spl.has_before) spl_end(a);
    a->spl.open = guid;
    a->spl.sel = -1;
    return true;
}

const KlySplineData *kly_editor_spline(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    EdSplineDoc *d = a ? open_doc(a) : NULL;
    return d ? &d->data : NULL;
}

bool kly_editor_spline_edit(KlyEditor *ed, const char *label, bool (*fn)(KlySplineData *s, void *user), void *user) {
    EdAnim *a = ed_anim(ed);
    EdSplineDoc *d = a ? open_doc(a) : NULL;
    if (!d) return false;
    spl_begin(a, label);
    bool ok = fn(&open_doc(a)->data, user);
    spl_changed(a);
    spl_end(a);
    return ok;
}

int32_t kly_editor_spline_selected(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    return a ? a->spl.sel : -1;
}

/* ---- point edits ---- */

static int32_t insert_point(EdAnim *a, uint32_t at, KlyVec3 p) {
    EdSplineDoc *d = open_doc(a);
    if (!d) return -1;
    KlySplinePoint np = { .pos = p, .handle = KLY_SPLINE_HANDLE_AUTO };
    if (at > d->data.points.len) at = d->data.points.len;
    kly_vec_insert_at(&d->data.points, at, np);
    return (int32_t)at;
}

static bool delete_point(EdAnim *a, int32_t i) {
    EdSplineDoc *d = open_doc(a);
    if (!d || i < 0 || (uint32_t)i >= d->data.points.len) return false;
    spl_begin(a, "Delete spline point");
    kly_vec_remove_at(&d->data.points, (uint32_t)i);
    spl_changed(a);
    spl_end(a);
    a->spl.sel = d->data.points.len ? KLY_MIN(i, (int32_t)d->data.points.len - 1) : -1;
    return true;
}

bool ed_anim_spline_delete_focused(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->spl.editing || !a->spl.point_picked || !open_doc(a) || a->spl.sel < 0 ||
        !kly_editor_panel_open(ed, "Splines"))
        return false;
    return delete_point(a, a->spl.sel);
}

/* ---- viewport ---- */

static bool project(KlyEditor *ed, KlyVec3 p, float *x, float *y) { return ed_viewport_project(ed, p, x, y); }

bool ed_surface_ray(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float *t);

/* Where a point under the mouse goes: the surface (with snapping, plus the
 * offset), else the drag plane. */
static bool place(KlyEditor *ed, EdAnim *a, KlyVec3 ro, KlyVec3 rd, KlyVec3 plane_p, KlyVec3 plane_n, KlyVec3 *out) {
    float t;
    if (a->spl.snap_surface && ed_surface_ray(ed, ro, rd, &t)) {
        *out = kly_v3_add(kly_v3_add(ro, kly_v3_scale(rd, t)), kly_v3(0, a->spl.surface_offset, 0));
        return true;
    }
    float den = kly_v3_dot(rd, plane_n);
    if (fabsf(den) < 1e-6f) return false;
    t = kly_v3_dot(kly_v3_sub(plane_p, ro), plane_n) / den;
    if (t <= 0) return false;
    *out = kly_v3_add(ro, kly_v3_scale(rd, t));
    return true;
}

/* The point on the curve nearest the mouse (screen space): segment and its
 * parameter; false if none within PICK_PX * 1.5. */
static bool curve_hit(KlyEditor *ed, const KlySplineData *s, float mx, float my, uint32_t *seg, float *t, KlyVec3 *at) {
    float best = PICK_PX * 1.5f;
    bool found = false;
    uint32_t segs = kly_spline_data_segments(s);
    for (uint32_t k = 0; k < segs; k++) {
        for (uint32_t j = 0; j <= CURVE_STEPS * 2; j++) {
            float u = (float)j / (float)(CURVE_STEPS * 2);
            KlyVec3 p = kly_spline_data_eval_segment(s, k, u);
            float x, y;
            if (!project(ed, p, &x, &y)) continue;
            float dd = hypotf(x - mx, y - my);
            if (dd < best) best = dd, *seg = k, *t = u, *at = p, found = true;
        }
    }
    return found;
}

static int hit_handle(KlyEditor *ed, const KlySplineData *s, int32_t sel, float mx, float my) {
    if (s->type != KLY_SPLINE_BEZIER || sel < 0 || (uint32_t)sel >= s->points.len) return 0;
    const KlySplinePoint *p = &s->points.data[sel];
    float x, y;
    if (project(ed, kly_v3_add(p->pos, p->out), &x, &y) && hypotf(x - mx, y - my) < PICK_PX) return ED_SPL_OUT;
    if (project(ed, kly_v3_add(p->pos, p->in), &x, &y) && hypotf(x - mx, y - my) < PICK_PX) return ED_SPL_IN;
    return 0;
}

static int32_t hit_point(KlyEditor *ed, const KlySplineData *s, float mx, float my) {
    int32_t best = -1;
    float bd = PICK_PX;
    for (uint32_t i = 0; i < s->points.len; i++) {
        float x, y;
        if (!project(ed, s->points.data[i].pos, &x, &y)) continue;
        float dd = hypotf(x - mx, y - my);
        if (dd < bd) bd = dd, best = (int32_t)i;
    }
    return best;
}

bool ed_anim_spline_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my) {
    EdAnim *a = ed_anim(ed);
    EdSplineDoc *d = a ? open_doc(a) : NULL;
    if (!d || !a->spl.editing || !kly_editor_panel_open(ed, "Splines")) {
        if (a && a->spl.drag) a->spl.drag = ED_SPL_NONE;
        return false;
    }
    EdSplineState *s = &a->spl;
    ImGuiIO *io = igGetIO_Nil();
    if (s->drag) {
        if (!igIsMouseDown_Nil(0)) {
            s->drag = ED_SPL_NONE;
            spl_end(a);
            return true;
        }
        if (igIsMouseDragging(0, 2.0f)) {
            KlyVec3 p;
            if (place(ed, a, ro, rd, s->drag_plane_p, s->drag_plane_n, &p)) {
                spl_restore(a);
                d = open_doc(a);
                KlySplinePoint *pt = &d->data.points.data[s->sel];
                if (s->drag == ED_SPL_POINT) {
                    pt->pos = a->spl.snap_surface ? p : kly_v3_add(p, s->drag_off);
                } else {
                    KlyVec3 h = kly_v3_sub(kly_v3_add(p, s->drag_off), pt->pos);
                    if (pt->handle == KLY_SPLINE_HANDLE_AUTO) pt->handle = KLY_SPLINE_HANDLE_ALIGNED;
                    if (s->drag == ED_SPL_OUT) pt->out = h;
                    else pt->in = h;
                    if (pt->handle == KLY_SPLINE_HANDLE_ALIGNED && s->drag == ED_SPL_IN) {
                        float lo = kly_v3_len(pt->out), li = kly_v3_len(h);
                        if (li > 1e-6f) pt->out = kly_v3_scale(h, -lo / li);
                    }
                }
                spl_changed(a);
            }
        }
        return true;
    }
    if (!igIsMouseClicked_Bool(0, false)) return false;
    s->point_picked = false;
    KlyVec3 n = kly_v3_scale(cam_forward(ed), -1.0f);
    int h = hit_handle(ed, &d->data, s->sel, mx, my);
    int32_t pi = h ? s->sel : hit_point(ed, &d->data, mx, my);
    if (pi >= 0 && !io->KeyCtrl && !io->KeyShift) {
        s->sel = pi;
        s->point_picked = true;
        const KlySplinePoint *pt = &d->data.points.data[pi];
        KlyVec3 grab = h == ED_SPL_OUT ? kly_v3_add(pt->pos, pt->out) : h == ED_SPL_IN ? kly_v3_add(pt->pos, pt->in) : pt->pos;
        s->drag = h ? (uint32_t)h : ED_SPL_POINT;
        s->drag_plane_p = grab;
        s->drag_plane_n = n;
        KlyVec3 hitp;
        s->drag_off = kly_v3(0, 0, 0);
        bool snap = s->snap_surface;
        s->snap_surface = false; /* the offset to the grab point in the plane */
        if (place(ed, a, ro, rd, grab, n, &hitp)) s->drag_off = kly_v3_sub(grab, hitp);
        s->snap_surface = snap;
        spl_begin(a, h ? "Move spline handle" : "Move spline point");
        return true;
    }
    if (io->KeyShift) { /* insert on the curve */
        uint32_t seg;
        float t;
        KlyVec3 at;
        if (!curve_hit(ed, &d->data, mx, my, &seg, &t, &at)) return false;
        spl_begin(a, "Insert spline point");
        s->sel = insert_point(a, seg + 1, at);
        s->point_picked = true;
        spl_changed(a);
        spl_end(a);
        return true;
    }
    if (io->KeyCtrl) { /* add after the selection (or at the end) */
        uint32_t np = d->data.points.len;
        int32_t after = s->sel >= 0 && (uint32_t)s->sel < np ? s->sel : (int32_t)np - 1;
        KlyVec3 ref = after >= 0 ? d->data.points.data[after].pos : kly_v3_add(ro, kly_v3_scale(rd, 10.0f));
        KlyVec3 p;
        if (!place(ed, a, ro, rd, ref, kly_v3(0, 1, 0), &p) && !place(ed, a, ro, rd, ref, n, &p)) return true;
        spl_begin(a, "Add spline point");
        s->sel = insert_point(a, (uint32_t)(after + 1), p);
        s->point_picked = true;
        spl_changed(a);
        spl_end(a);
        return true;
    }
    return false;
}

static void draw_curve(KlyEditor *ed, ImDrawList *dl, const KlySplineData *s, ImU32 col, float w) {
    uint32_t segs = kly_spline_data_segments(s);
    for (uint32_t k = 0; k < segs; k++) {
        KlyVec3 prev = kly_spline_data_eval_segment(s, k, 0.0f);
        for (uint32_t j = 1; j <= CURVE_STEPS; j++) {
            KlyVec3 p = kly_spline_data_eval_segment(s, k, (float)j / CURVE_STEPS);
            ed_viewport_line(ed, dl, prev, p, col, w);
            prev = p;
        }
    }
}

void ed_anim_spline_overlay(KlyEditor *ed, void *draw_list) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    ImDrawList *dl = draw_list;
    a->spl.drawn = 0;
    EdSplineDoc *od = open_doc(a);
    if (a->spl.show_all) {
        kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
            if (d == od) continue;
            draw_curve(ed, dl, &d->data, ed_alpha(tc(ed, ED_COL_TEXT_DIM), 0.45f), 1.5f);
            kly_vec_foreach(const KlySplinePoint, p, &d->data.points) {
                float x, y;
                if (project(ed, p->pos, &x, &y))
                    ImDrawList_AddCircleFilled(dl, ed_v2(x, y), 2.5f, ed_alpha(tc(ed, ED_COL_TEXT_DIM), 0.5f), 8);
            }
            a->spl.drawn++;
        }
    }
    if (!od) return;
    const KlySplineData *s = &od->data;
    bool live = a->spl.editing && kly_editor_panel_open(ed, "Splines");
    ImU32 col = live ? tc(ed, ED_COL_ACCENT) : ed_alpha(tc(ed, ED_COL_ACCENT), 0.6f);
    draw_curve(ed, dl, s, col, 2.5f);
    a->spl.drawn++;
    for (uint32_t i = 0; i < s->points.len; i++) {
        const KlySplinePoint *p = &s->points.data[i];
        float x, y;
        bool sel = (int32_t)i == a->spl.sel;
        if (sel && s->type == KLY_SPLINE_BEZIER) {
            KlyVec3 hi = kly_v3_add(p->pos, p->in), ho = kly_v3_add(p->pos, p->out);
            ImU32 hc = tc(ed, ED_COL_WARNING);
            ed_viewport_line(ed, dl, hi, ho, ed_alpha(hc, 0.8f), 1.5f);
            if (project(ed, hi, &x, &y)) {
                ImDrawList_AddCircleFilled(dl, ed_v2(x, y), 4.5f, hc, 10);
                ed_kui_anchor_rect("spl.handle_in", x - 5, y - 5, 10, 10);
            }
            if (project(ed, ho, &x, &y)) {
                ImDrawList_AddCircleFilled(dl, ed_v2(x, y), 4.5f, hc, 10);
                ed_kui_anchor_rect("spl.handle_out", x - 5, y - 5, 10, 10);
            }
        }
        if (!project(ed, p->pos, &x, &y)) continue;
        ImDrawList_AddCircleFilled(dl, ed_v2(x, y), sel ? 7.0f : 5.5f, sel ? tc(ed, ED_COL_ACCENT_HOVER) : col, 12);
        ImDrawList_AddCircle(dl, ed_v2(x, y), sel ? 7.0f : 5.5f, 0xff000000u, 12, 1.0f);
        char an[48];
        snprintf(an, sizeof an, "spl.point.%u", i);
        ed_kui_anchor_rect(an, x - 6, y - 6, 12, 12);
        if (i == 0) {
            KlyStr stem = kly_path_stem(kly_str(od->path));
            ImDrawList_AddText_Vec2(dl, ed_v2(x + 9, y - 9), col, stem.ptr, stem.ptr + stem.len);
        }
    }
}

/* ---- panel ---- */

static void file_label(EdAnim *a, const EdSplineDoc *d, char *out, size_t cap) {
    size_t rl = strlen(a->ed->root) + strlen("/assets/");
    snprintf(out, cap, "%s%s", strlen(d->path) > rl ? d->path + rl : d->path, d->dirty ? "*" : "");
}

/* Puts a dolly camera on the open spline (disabled: a timeline's shot),
 * looking at the selected entity when there is one. */
KlyEntity ed_anim_create_camera(KlyEditor *ed, int kind, uint64_t path);

static void point_inspector(KlyEditor *ed, EdAnim *a, EdSplineDoc *d) {
    int32_t i = a->spl.sel;
    if (i < 0 || (uint32_t)i >= d->data.points.len) {
        kui_text_dim("Click a point in the viewport (or a row above) to edit it.");
        return;
    }
    KlySplinePoint p = d->data.points.data[i];
    bool bez = d->data.type == KLY_SPLINE_BEZIER;
    bool ch = false;
    char head[48];
    snprintf(head, sizeof head, "Point %d", i);
    kui_heading(head);
    if (!kui_props_begin("splpt")) return;
    float pos[3] = { p.pos.x, p.pos.y, p.pos.z };
    if (kui_prop_vec("position", pos, 3, 0.02f, 0, 0, "m")) p.pos = kly_v3(pos[0], pos[1], pos[2]), ch = true;
    ed_kui_anchor("spl.pos");
    double tilt = p.tilt / KLY_DEG2RAD;
    if (kui_prop_float("tilt", &tilt, 0.5, -360, 360, "deg")) p.tilt = (float)(tilt * KLY_DEG2RAD), ch = true;
    ed_kui_anchor("spl.tilt");
    if (bez) {
        int64_t hm = p.handle;
        static const int64_t vals[3] = { 0, 1, 2 };
        if (kui_prop_enum("handles", &hm, handle_labels, vals, 3)) p.handle = (uint32_t)hm, ch = true;
        ed_kui_anchor("spl.handle");
        float hin[3] = { p.in.x, p.in.y, p.in.z }, hout[3] = { p.out.x, p.out.y, p.out.z };
        if (p.handle == KLY_SPLINE_HANDLE_AUTO) igBeginDisabled(true);
        if (kui_prop_vec("in", hin, 3, 0.02f, 0, 0, "m")) {
            p.in = kly_v3(hin[0], hin[1], hin[2]), ch = true;
            if (p.handle == KLY_SPLINE_HANDLE_ALIGNED && kly_v3_len(p.in) > 1e-6f)
                p.out = kly_v3_scale(kly_v3_norm(p.in), -kly_v3_len(p.out));
        }
        ed_kui_anchor("spl.in");
        if (kui_prop_vec("out", hout, 3, 0.02f, 0, 0, "m")) p.out = kly_v3(hout[0], hout[1], hout[2]), ch = true;
        ed_kui_anchor("spl.out");
        if (p.handle == KLY_SPLINE_HANDLE_AUTO) igEndDisabled();
    }
    kui_props_end();
    if (ch) {
        spl_begin(a, "Edit spline point");
        d = open_doc(a);
        d->data.points.data[i] = p;
        spl_changed(a);
    }
    (void)ed;
}

static void ed_anim_splines_panel_body(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->project) return;
    EdSplineState *s = &a->spl;
    /* new */
    igSetNextItemWidth(160);
    igInputText("##splname", s->new_name, sizeof s->new_name, 0, NULL, NULL);
    ed_kui_anchor("spl.name");
    igSameLine(0, 4);
    if (kui_button_primary(KUI_ICON_PLUS " New Spline")) kly_editor_spline_new(ed, s->new_name);
    ed_kui_anchor("spl.new");
    kui_tooltip("Writes assets/anim/<name>.kspline with two points ahead of the view, and edits it");
    if (s->status[0]) kui_text_dim("%s", s->status);
    kui_checkbox("Show every spline", &s->show_all);
    kui_separator();
    /* list */
    kly_vec_foreach(EdSplineDoc, d, &s->docs) {
        char lbl[300], an[320];
        file_label(a, d, lbl, sizeof lbl);
        if (kui_selectable(lbl, d->guid == s->open)) kly_editor_spline_open(ed, d->guid);
        size_t rl = strlen(ed->root) + strlen("/assets/");
        snprintf(an, sizeof an, "spl.open.%s", strlen(d->path) > rl ? d->path + rl : d->path);
        ed_kui_anchor(an);
    }
    if (!s->docs.len) kui_text_dim("No .kspline files under assets/.");
    EdSplineDoc *d = open_doc(a);
    if (!d) return;
    kui_separator();
    kui_checkbox("Edit points in the viewport", &s->editing);
    ed_kui_anchor("spl.edit");
    kui_tooltip("Click a point to select and drag it; Ctrl+click adds a point after the selected one; Shift+click on the "
                "curve inserts one; Del or X removes the selected point");
    kui_checkbox("Snap to surfaces", &s->snap_surface);
    ed_kui_anchor("spl.snap");
    if (s->snap_surface) {
        igSameLine(0, 8);
        igSetNextItemWidth(90);
        igDragFloat("##off", &s->surface_offset, 0.05f, -100.0f, 100.0f, "+%.2f m", 0);
        ed_kui_anchor("spl.snap_offset");
    }
    KlySplineData before;
    kly_spline_data_copy(&before, &d->data);
    bool ch = false;
    if (kui_props_begin("splprops")) {
        int64_t type = d->data.type;
        static const int64_t tv[3] = { KLY_SPLINE_POLYLINE, KLY_SPLINE_CATMULL_ROM, KLY_SPLINE_BEZIER };
        if (kui_prop_enum("type", &type, type_labels, tv, 3)) {
            if (type == KLY_SPLINE_BEZIER && d->data.type != KLY_SPLINE_BEZIER)
                kly_vec_foreach(KlySplinePoint, p, &d->data.points) p->handle = KLY_SPLINE_HANDLE_AUTO;
            d->data.type = (uint32_t)type, ch = true;
        }
        ed_kui_anchor("spl.type");
        bool closed = d->data.closed;
        if (kui_prop_bool("closed", &closed)) d->data.closed = closed, ch = true;
        ed_kui_anchor("spl.closed");
        kui_prop_readonly("length", "%.2f m", kly_anim_library_spline(a->lib, d->guid)
                                                  ? (double)kly_spline_length(kly_anim_library_spline(a->lib, d->guid))
                                                  : 0.0);
        kui_prop_id("guid", d->guid);
        kui_props_end();
    }
    if (ch) {
        /* applied in place: record against the copy taken before */
        KlySplineData now = d->data;
        d->data = before;
        spl_begin(a, "Edit spline");
        d = open_doc(a);
        kly_spline_data_free(&d->data);
        d->data = now;
        spl_changed(a);
        spl_end(a);
    } else {
        kly_spline_data_free(&before);
    }
    d = open_doc(a);
    /* points */
    if (kui_button(KUI_ICON_PLUS " Point")) {
        uint32_t np = d->data.points.len;
        int32_t after = s->sel >= 0 && (uint32_t)s->sel < np ? s->sel : (int32_t)np - 1;
        KlyVec3 p = after >= 0 ? d->data.points.data[after].pos : ed->vp.cam.pos;
        if (after >= 0 && (uint32_t)after + 1 < np) /* halfway to the next */
            p = kly_v3_lerp(p, d->data.points.data[after + 1].pos, 0.5f);
        else if (after >= 1)
            p = kly_v3_add(p, kly_v3_sub(p, d->data.points.data[after - 1].pos));
        else
            p = kly_v3_add(p, kly_v3(1, 0, 0));
        spl_begin(a, "Add spline point");
        s->sel = insert_point(a, (uint32_t)(after + 1), p);
        spl_changed(a);
        spl_end(a);
    }
    ed_kui_anchor("spl.add");
    kui_same_line();
    if (kui_button(KUI_ICON_TRASH " Point")) delete_point(a, s->sel);
    ed_kui_anchor("spl.delete");
    kui_same_line();
    if (kui_button("Create Dolly Camera")) ed_anim_create_camera(ed, 2, d->guid);
    ed_kui_anchor("spl.dolly");
    kui_tooltip("A dolly camera on this spline (disabled until a timeline's camera track uses it), looking at the "
                "selected entity");
    d = open_doc(a);
    if (!d) return;
    for (uint32_t i = 0; i < d->data.points.len; i++) {
        KlyVec3 p = d->data.points.data[i].pos;
        char lbl[96], an[32];
        snprintf(lbl, sizeof lbl, "%u   %.2f  %.2f  %.2f", i, (double)p.x, (double)p.y, (double)p.z);
        if (kui_selectable(lbl, (int32_t)i == s->sel)) s->sel = (int32_t)i, s->point_picked = true;
        snprintf(an, sizeof an, "spl.row.%u", i);
        ed_kui_anchor(an);
    }
    point_inspector(ed, a, d);
    /* a numeric edit's gesture ends when no widget is active */
    if (s->has_before && !s->drag && !igIsAnyItemActive()) spl_end(a);
}

/* ---- files (ed_files.c hooks) ---- */

bool ed_anim_spline_holds(EdAnim *a, const char *abs, bool *dirty) {
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
        if (strcmp(d->path, abs) != 0) continue;
        if (dirty) *dirty = d->dirty;
        return true;
    }
    return false;
}

bool ed_anim_spline_reload(EdAnim *a, const char *abs) {
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
        if (strcmp(d->path, abs) != 0) continue;
        KlySplineData s;
        if (!kly_spline_data_load(abs, &s)) {
            kly_spline_data_free(&s);
            return false;
        }
        uint64_t g = d->guid;
        kly_spline_data_free(&d->data);
        d->data = s;
        if (!d->data.guid) d->data.guid = g;
        d->dirty = false;
        if (a->spl.open == g && a->spl.sel >= (int32_t)d->data.points.len) a->spl.sel = -1;
        publish(a, d);
        return true;
    }
    return false;
}

uint32_t ed_anim_spline_unsaved(EdAnim *a, void (*name)(KlyEditor *, KlyStrBuf *, const char *), KlyStrBuf *names) {
    uint32_t n = 0;
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) {
        if (!d->dirty) continue;
        name(a->ed, names, d->path);
        n++;
    }
    return n;
}

void ed_anim_spline_mark_unsaved(EdAnim *a, const char *abs) {
    kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) if (strcmp(d->path, abs) == 0) d->dirty = true;
}

/* The panel's own property rows read like the Inspector's. */
void ed_anim_splines_panel(KlyEditor *ed, void *user) {
    ed_kui_humanise_labels(true);
    ed_anim_splines_panel_body(ed, user);
    ed_kui_humanise_labels(false);
}
