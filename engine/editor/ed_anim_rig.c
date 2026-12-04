/* Klytotech editor — the Rig Setup panel.
 *
 * The rig setup (kly/anim_pose.h: constraints, drivers, follow-path
 * splines) of the selected entity's KlyAnimRig, edited in place:
 *
 *   constraints  type, owner bone, influence, space (copy / limit types)
 *                and its custom-space frame, target (none, a bone with
 *                head / tail, an external target slot, a fixed point),
 *                and the type's own settings (IK chain, solver, pole;
 *                axes, offsets, limits; distance; track axes; stretch;
 *                follow path's spline, offset and axes);
 *   drivers      the driven channel (path + index), the expression with a
 *                live compile error, its variables (name, type, the paths
 *                they read, index / transform channel / space);
 *   splines      the library splines follow-path constraints index, picked
 *                by name (their .kspline paths);
 *   targets      the names of the external targets (an entity picked in
 *                the scene is named by its GUID, "@0x.."; a descendant path
 *                works too); constraints pick their slot by that name.
 *
 * Every edit goes to the editor's animation library at once (as text, so
 * the setup keeps resolving by bone name when the skeleton is re-imported),
 * so the viewport's pose preview (which evaluates setups like Anim.tick,
 * kly_rig_setup_eval) shows it; one undo step per edit or drag. Saving
 * writes the setup back into the .kanim it was loaded from (its `rig` node
 * replaced), or a new assets/anim/rigs/<name>.kanim for a setup made here.
 *
 * UI anchors: rig.new, rig.add_con, rig.add_con.<type>, rig.con.<i>,
 * rig.con.<i>.<field>, rig.con.<i>.remove, rig.add_drv, rig.drv.<i>.path,
 * rig.drv.<i>.expr, rig.drv.<i>.error, rig.drv.<i>.add_var,
 * rig.drv.<i>.var.<j>.<field>, rig.drv.<i>.remove, rig.add_spline,
 * rig.spline.<i>, rig.add_target, rig.target.<i>, rig.target.<i>.entity,
 * rig.target.<i>.remove. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- text form (snapshots, the library, files) ---- */

/* The setup as a `rig` node's text (bone names, not indices). */
static char *setup_text(const KlyRigSetup *s, const KlySkeleton *skel) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_rig_setup_write_kdl(s, skel, &d, &d.root);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&d.root, &sb);
    kly_kdl_free(&d);
    char *t = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return t;
}

/* Parses setup text; false (message in err) if it doesn't resolve. */
static bool setup_parse(const char *text, const KlySkeleton *skel, KlyRigSetup *out, KlyStrBuf *err) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok = kly_kdl_parse(&d, kly_str(text));
    const KlyKdlNode *rn = ok ? kly_kdl_child(&d.root, "rig") : NULL;
    ok = rn && kly_rig_setup_read_kdl(rn, skel, out, err);
    if (!ok) {
        if (!rn) kly_rig_setup_init(out);
        if (err && !err->len) kly_sb_append_c(err, "unreadable rig setup");
    }
    kly_kdl_free(&d);
    return ok;
}

static bool library_put(EdAnim *a, uint64_t id, uint64_t skel, const char *text, KlyStrBuf *err) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok = kly_kdl_parse(&d, kly_str(text));
    const KlyKdlNode *rn = ok ? kly_kdl_child(&d.root, "rig") : NULL;
    ok = rn && kly_anim_library_add_setup_kdl(a->lib, id, skel, rn, err);
    kly_kdl_free(&d);
    return ok;
}

static void mark_dirty(EdAnim *a, uint64_t id, uint64_t skel) {
    kly_vec_foreach(EdRigDirty, d, &a->rig.dirty) if (d->id == id) return;
    kly_vec_push(&a->rig.dirty, ((EdRigDirty){ id, skel }));
}

/* ---- the working copy ---- */

static void work_clear(EdRigState *r) {
    if (r->have) kly_rig_setup_free(&r->work);
    r->have = false;
    r->id = r->skel_id = 0;
    r->status[0] = 0;
}

static void compile_all(EdRigState *r) {
    r->driver_errors.len = 0;
    kly_vec_foreach(KlyDriver, d, &r->work.drivers) {
        EdRigError e = { { 0 } };
        KlyStrBuf err = { 0 };
        if (!kly_driver_compile(d, &err)) snprintf(e.text, sizeof e.text, "%s", err.len ? kly_sb_cstr(&err) : "invalid");
        kly_sb_free(&err);
        kly_vec_push(&r->driver_errors, e);
    }
}

/* (Re)loads the working copy from the library. */
static void work_load(EdAnim *a, KlyEntity e, uint64_t id, uint64_t skel_id) {
    EdRigState *r = &a->rig;
    work_clear(r);
    r->entity = e;
    r->id = id;
    r->skel_id = skel_id;
    r->lib_gen = kly_anim_library_generation(a->lib);
    const KlySkeleton *skel = kly_anim_library_skeleton(a->lib, skel_id);
    const KlyRigSetup *s = kly_anim_library_setup(a->lib, id);
    if (!skel || !s) return;
    char *t = setup_text(s, skel);
    r->have = setup_parse(t, skel, &r->work, NULL);
    kly_free(t);
    compile_all(r);
}

/* ---- undo ---- */

typedef struct RigCmd {
    EdAnim *a;
    uint64_t id, skel;
    char *text[2];
} RigCmd;

static void rig_apply(RigCmd *c, int side) {
    EdAnim *a = c->a;
    library_put(a, c->id, c->skel, c->text[side], NULL);
    mark_dirty(a, c->id, c->skel);
    if (a->rig.id == c->id) work_load(a, a->rig.entity, c->id, c->skel);
}
static void rig_undo(void *p) { rig_apply(p, 0); }
static void rig_redo(void *p) { rig_apply(p, 1); }
static void rig_free(void *p) {
    RigCmd *c = p;
    kly_free(c->text[0]);
    kly_free(c->text[1]);
    kly_free(c);
}

/* Opens a gesture (the text before it); repeated calls inside one are no-ops. */
static void edit_begin(EdAnim *a, const char *label) {
    EdRigState *r = &a->rig;
    if (r->before || !r->have) return;
    r->before = setup_text(&r->work, kly_anim_library_skeleton(a->lib, r->skel_id));
    snprintf(r->before_label, sizeof r->before_label, "%s", label);
}

/* The working copy changed: compile, publish to the library. */
static void edit_apply(EdAnim *a) {
    EdRigState *r = &a->rig;
    const KlySkeleton *skel = kly_anim_library_skeleton(a->lib, r->skel_id);
    if (!r->have || !skel) return;
    compile_all(r);
    char *t = setup_text(&r->work, skel);
    KlyStrBuf err = { 0 };
    if (!library_put(a, r->id, r->skel_id, t, &err)) snprintf(r->status, sizeof r->status, "%s", kly_sb_cstr(&err));
    else r->status[0] = 0;
    kly_sb_free(&err);
    kly_free(t);
    r->lib_gen = kly_anim_library_generation(a->lib);
    mark_dirty(a, r->id, r->skel_id);
}

static void edit_end(EdAnim *a) {
    EdRigState *r = &a->rig;
    if (!r->before) return;
    char *after = setup_text(&r->work, kly_anim_library_skeleton(a->lib, r->skel_id));
    if (strcmp(after, r->before) == 0 || !a->ed->undo) {
        kly_free(after);
        kly_free(r->before);
    } else {
        RigCmd *c = KLY_NEW(RigCmd);
        c->a = a;
        c->id = r->id;
        c->skel = r->skel_id;
        c->text[0] = r->before;
        c->text[1] = after;
        kly_undo_push(a->ed->undo, &(KlyUndoCommandDesc){ .label = r->before_label, .redo = rig_redo, .undo = rig_undo,
                                                           .free = rig_free, .data = c });
    }
    r->before = NULL;
}

/* One discrete edit: begin, apply, end. */
static void edit_once(EdAnim *a, const char *label) {
    edit_begin(a, label);
    edit_apply(a);
    edit_end(a);
}

/* A continuous edit (drags, typing): applied every frame, one undo step
 * when the widget is released. */
static void edit_live(EdAnim *a, const char *label) {
    edit_begin(a, label);
    edit_apply(a);
}

/* ---- saving ---- */

/* The ordinal-th `rig` node of a .kanim (top level first, then inside kanim). */
static KlyKdlNode *nth_rig(KlyKdlDoc *d, uint32_t ordinal) {
    uint32_t k = 0;
    KlyKdlNode *kanim = (KlyKdlNode *)kly_kdl_child(&d->root, "kanim");
    for (int pass = 0; pass < 2; pass++) {
        KlyKdlNode *parent = pass == 0 ? &d->root : kanim;
        for (KlyKdlNode *n = parent ? parent->first_child : NULL; n; n = n->next)
            if (strcmp(n->name, "rig") == 0 && k++ == ordinal) return n;
    }
    return NULL;
}

/* Replaces node's children with those of a fresh rig node written into the
 * same document (its id / skeleton props stay). */
static void replace_children(KlyKdlDoc *d, KlyKdlNode *node, const KlyRigSetup *s, const KlySkeleton *skel) {
    kly_rig_setup_write_kdl(s, skel, d, &d->root);
    KlyKdlNode *fresh = d->root.last_child, *prev = NULL;
    for (KlyKdlNode *n = d->root.first_child; n && n != fresh; n = n->next) prev = n;
    if (prev) prev->next = NULL;
    else d->root.first_child = NULL;
    d->root.last_child = prev;
    d->root.child_count--;
    node->first_child = fresh->first_child;
    node->last_child = fresh->last_child;
    node->child_count = fresh->child_count;
}

static bool save_one(EdAnim *a, const EdRigDirty *dt) {
    const KlySkeleton *skel = kly_anim_library_skeleton(a->lib, dt->skel);
    const KlyRigSetup *s = kly_anim_library_setup(a->lib, dt->id);
    if (!skel || !s) return true; /* nothing resolvable to write */
    const char *path = NULL;
    uint32_t ordinal = 0;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok;
    if (kly_anim_library_setup_file(a->lib, dt->id, &path, &ordinal) && kly_kdl_parse_file(&d, path) && nth_rig(&d, ordinal)) {
        replace_children(&d, nth_rig(&d, ordinal), s, skel);
        ok = kly_kdl_write_file(&d, path);
        if (ok) ed_files_synced(a->ed, path);
    } else {
        /* made here: a file of its own */
        kly_kdl_free(&d);
        kly_kdl_init(&d);
        kly_rig_setup_write_kdl(s, skel, &d, &d.root);
        KlyKdlNode *rn = d.root.last_child;
        kly_kdl_prop(&d, rn, "id", kly_kdl_uint(dt->id));
        kly_kdl_prop(&d, rn, "skeleton", kly_kdl_uint(dt->skel));
        const char *own = NULL;
        kly_vec_foreach(EdRigFile, f, &a->rig.files) if (f->id == dt->id) own = f->path;
        KlyStrBuf p = { 0 };
        if (own) {
            kly_sb_append_c(&p, own);
        } else {
            char rel[96];
            snprintf(rel, sizeof rel, "assets/anim/rigs/rig_%016llx.kanim", (unsigned long long)dt->id);
            kly_path_join(&p, a->ed->root, rel);
        }
        KlyStr dir = kly_path_dirname(kly_sb_str(&p));
        char *ds = kly_strndup(dir.ptr, dir.len);
        kly_fs_mkdirs(ds);
        kly_free(ds);
        ok = kly_kdl_write_file(&d, kly_sb_cstr(&p));
        if (ok) ed_files_synced(a->ed, kly_sb_cstr(&p));
        kly_sb_free(&p);
    }
    kly_kdl_free(&d);
    if (!ok) kly_log_error("editor: could not write the rig setup %llu", (unsigned long long)dt->id);
    return ok;
}

bool ed_anim_rig_save(EdAnim *a) {
    bool ok = true;
    kly_vec_foreach(EdRigDirty, d, &a->rig.dirty) ok &= save_one(a, d);
    if (ok) a->rig.dirty.len = 0;
    return ok;
}

void ed_anim_rig_free(EdAnim *a) {
    EdRigState *r = &a->rig;
    work_clear(r);
    kly_free(r->before);
    r->before = NULL;
    kly_vec_free(&r->dirty);
    kly_vec_free(&r->driver_errors);
    kly_vec_foreach(EdRigFile, f, &r->files) kly_free(f->path);
    kly_vec_free(&r->files);
}

/* ---- the panel ---- */

static const char *const con_types[KLY_CON_COUNT] = { "IK", "Copy Location", "Copy Rotation", "Copy Scale", "Limit Location",
                                                      "Limit Rotation", "Limit Scale", "Limit Distance", "Damped Track",
                                                      "Track To", "Stretch To", "Child Of", "Follow Path" };
static const char *const space_ui[KLY_SPACE_COUNT] = { "World", "Local (with parent)", "Pose", "Custom", "Local (rest)" };
static const char *const axis_ui[6] = { "X", "Y", "Z", "-X", "-Y", "-Z" };
static const char *const solver_ui[4] = { "Auto", "Two bone", "CCD", "FABRIK" };
static const char *const dist_ui[3] = { "Inside", "Outside", "Surface" };
static const char *const var_ui[4] = { "Single property", "Transform channel", "Rotational difference", "Distance" };
static const char *const chan_ui[9] = { "X Location", "Y Location", "Z Location", "X Rotation", "Y Rotation",
                                        "Z Rotation", "X Scale", "Y Scale", "Z Scale" };
static const char *const target_ui[4] = { "None", "Bone", "External", "Point" };

static bool uses_space(uint32_t t) {
    return t == KLY_CON_COPY_LOCATION || t == KLY_CON_COPY_ROTATION || t == KLY_CON_COPY_SCALE || t == KLY_CON_LIMIT_LOCATION ||
           t == KLY_CON_LIMIT_ROTATION || t == KLY_CON_LIMIT_SCALE;
}

static bool uses_target(uint32_t t) {
    return t != KLY_CON_LIMIT_LOCATION && t != KLY_CON_LIMIT_ROTATION && t != KLY_CON_LIMIT_SCALE && t != KLY_CON_FOLLOW_PATH;
}

/* A label in the property table, then an anonymous widget anchored as `an`. */
static void row(const char *label) { kui_prop_label(label, NULL); }

static bool combo(const char *an, int *v, const char *const *names, int count) {
    bool changed = false;
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    if (igBeginCombo(id, *v >= 0 && *v < count ? names[*v] : "?", ImGuiComboFlags_HeightLargest)) {
        for (int i = 0; i < count; i++) {
            if (igSelectable_Bool(names[i], i == *v, 0, ed_v2(0, 0)) && i != *v) {
                *v = i;
                changed = true;
            }
            char item[128];
            snprintf(item, sizeof item, "%s.%d", an, i);
            ed_kui_anchor(item);
        }
        igEndCombo();
    }
    ed_kui_anchor(an);
    return changed;
}

/* A bone picker (-1 = none when allow_none). */
static bool bone_combo(const char *an, int32_t *bone, const KlySkeleton *skel, bool allow_none) {
    uint32_t n = kly_skeleton_bone_count(skel);
    const char *cur = *bone >= 0 && (uint32_t)*bone < n ? kly_skeleton_bone(skel, (uint32_t)*bone)->name : "(none)";
    bool changed = false;
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    if (igBeginCombo(id, cur, ImGuiComboFlags_HeightLargest)) {
        if (allow_none && igSelectable_Bool("(none)", *bone < 0, 0, ed_v2(0, 0)) && *bone >= 0) *bone = -1, changed = true;
        for (uint32_t i = 0; i < n; i++) {
            const char *nm = kly_skeleton_bone(skel, i)->name;
            if (igSelectable_Bool(nm, (int32_t)i == *bone, 0, ed_v2(0, 0)) && (int32_t)i != *bone) *bone = (int32_t)i, changed = true;
            char item[160];
            snprintf(item, sizeof item, "%s.%s", an, nm);
            ed_kui_anchor(item);
        }
        igEndCombo();
    }
    ed_kui_anchor(an);
    return changed;
}

static bool float_field(const char *an, float *v, float speed, float lo, float hi) {
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    bool r = igDragFloat(id, v, speed, lo, hi, "%.3f", lo < hi ? ImGuiSliderFlags_AlwaysClamp : 0);
    ed_kui_anchor(an);
    return r;
}

static bool int_field(const char *an, int *v, int lo, int hi) {
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    bool r = igDragInt(id, v, 0.2f, lo, hi, "%d", ImGuiSliderFlags_AlwaysClamp);
    ed_kui_anchor(an);
    return r;
}

static bool vec3_field(const char *an, KlyVec3 *v) {
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    bool r = igDragFloat3(id, &v->x, 0.01f, 0, 0, "%.3f", 0);
    ed_kui_anchor(an);
    return r;
}

static bool check(const char *an, const char *label, uint32_t *flags, uint32_t bit) {
    bool on = (*flags & bit) != 0;
    char id[160];
    snprintf(id, sizeof id, "%s##%s", label, an);
    bool r = igCheckbox(id, &on);
    ed_kui_anchor(an);
    if (r) *flags = on ? (*flags | bit) : (*flags & ~bit);
    return r;
}

/* Text of an owned string field; replaced when edited. */
static bool text_field(const char *an, char **s, size_t cap_hint) {
    char buf[256];
    snprintf(buf, sizeof buf, "%s", *s ? *s : "");
    char id[96];
    snprintf(id, sizeof id, "##%s", an);
    bool r = igInputText(id, buf, KLY_MIN(cap_hint, sizeof buf), 0, NULL, NULL);
    ed_kui_anchor(an);
    if (r) {
        kly_free(*s);
        *s = kly_strdup(buf);
    }
    return r;
}

/* After a widget: live edits while it is active, one undo step on release. */
static void track_edit(EdAnim *a, bool changed, const char *label) {
    if (changed) edit_live(a, label);
    if (igIsItemDeactivated()) edit_end(a);
}

/* What a target name names in the editor's scene ("@<guid>" or a
 * descendant path of the rig's entity), for display. */
static KlyEntity target_entity(EdAnim *a, const char *name) {
    KlyEcs *ecs = a->ed->ecs;
    if (!ecs || !name || !name[0]) return KLY_ENTITY_NULL;
    if (name[0] == '@') {
        uint64_t g = strtoull(name + 1, NULL, 0);
        return g ? kly_entity_by_guid(ecs, g) : KLY_ENTITY_NULL;
    }
    KlyEntity e = a->rig.entity;
    const char *s = name;
    while (*s && e) {
        const char *slash = strchr(s, '/');
        size_t n = slash ? (size_t)(slash - s) : strlen(s);
        KlyEntity found = KLY_ENTITY_NULL;
        KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ } } });
        for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
            for (uint32_t i = 0; i < it.count; i++) {
                const char *nm = kly_field(&it, KlyName, 0)[i].name;
                if (nm && strlen(nm) == n && memcmp(nm, s, n) == 0 &&
                    kly_target(ecs, it.entities[i], KLY_ID(ChildOf), 0) == e && (!found || it.entities[i] < found))
                    found = it.entities[i];
            }
        kly_query_free(ecs, q);
        e = found;
        s += n + (slash ? 1 : 0);
    }
    return e;
}

/* "<index>  <name>" of an external target slot. */
static void target_label(EdAnim *a, uint32_t i, char *out, size_t cap) {
    const KlyRigSetup *w = &a->rig.work;
    const char *nm = i < w->targets.len ? w->targets.data[i] : NULL;
    KlyEntity e = target_entity(a, nm);
    const char *en = e ? kly_entity_name(a->ed->ecs, e) : NULL;
    if (!nm || !nm[0]) snprintf(out, cap, "%u  (set by game code)", i);
    else if (en && en[0] && nm[0] == '@') snprintf(out, cap, "%u  %s", i, en);
    else snprintf(out, cap, "%u  %s%s", i, nm, e ? "" : " (not found)");
}

/* A spline of the library by name (its .kspline path), else its id. */
static void spline_label(EdAnim *a, uint64_t id, char *out, size_t cap) {
    const char *nm = kly_anim_library_spline_name(a->lib, id);
    if (nm) snprintf(out, cap, "%s", nm);
    else if (id) snprintf(out, cap, "%llu%s", (unsigned long long)id, kly_anim_library_spline(a->lib, id) ? "" : " (missing)");
    else snprintf(out, cap, "(none)");
}

/* Sets target slot `index` to name entity e of the editor's scene (by its
 * GUID; 0 clears the name), adding slots up to it. */
static bool target_pick(EdAnim *a, uint32_t index, KlyEntity e) {
    KlyRigSetup *w = &a->rig.work;
    uint64_t g = e ? kly_entity_guid(a->ed->ecs, e) : 0;
    if (e && !g) {
        snprintf(a->rig.status, sizeof a->rig.status, "That entity has no GUID to refer to it by");
        return false;
    }
    while (w->targets.len <= index) kly_vec_push(&w->targets, kly_strdup(""));
    char name[40];
    if (g) snprintf(name, sizeof name, "@0x%llx", (unsigned long long)g);
    else name[0] = 0;
    kly_free(w->targets.data[index]);
    w->targets.data[index] = kly_strdup(name);
    return true;
}

static bool target_ui_rows(EdAnim *a, const char *an, KlyConTarget *t, const KlySkeleton *skel) {
    char key[128];
    int kind = !t->valid ? 0 : t->bone >= 0 ? 1 : t->external >= 0 ? 2 : 3;
    bool changed = false;
    snprintf(key, sizeof key, "%s.kind", an);
    if (combo(key, &kind, target_ui, 4)) {
        *t = (KlyConTarget){ -1, -1, 0, t->point, kind != 0 };
        if (kind == 1) t->bone = 0;
        if (kind == 2) t->external = 0;
        changed = true;
    }
    if (kind == 1) {
        row("  bone");
        snprintf(key, sizeof key, "%s.bone", an);
        changed |= bone_combo(key, &t->bone, skel, false);
        row("  head / tail");
        snprintf(key, sizeof key, "%s.head_tail", an);
        bool c = float_field(key, &t->head_tail, 0.01f, 0, 1);
        track_edit(a, c, "Edit constraint target");
    } else if (kind == 2) {
        /* the setup's external targets by name, or a new one */
        row("  target");
        snprintf(key, sizeof key, "%s.external", an);
        uint32_t n = a->rig.work.targets.len;
        char cur[200], id[160];
        target_label(a, (uint32_t)t->external, cur, sizeof cur);
        snprintf(id, sizeof id, "##%s", key);
        if (igBeginCombo(id, cur, ImGuiComboFlags_HeightLargest)) {
            for (uint32_t i = 0; i < n || i <= (uint32_t)t->external; i++) {
                char lb[200], item[160];
                target_label(a, i, lb, sizeof lb);
                if (igSelectable_Bool(lb, (int32_t)i == t->external, 0, ed_v2(0, 0)) && (int32_t)i != t->external)
                    t->external = (int32_t)i, changed = true;
                snprintf(item, sizeof item, "%s.%u", key, i);
                ed_kui_anchor(item);
            }
            uint32_t next = n; /* a slot after the named ones */
            if (igSelectable_Bool("(new target)", false, 0, ed_v2(0, 0))) {
                while (a->rig.work.targets.len < next + 1) kly_vec_push(&a->rig.work.targets, kly_strdup(""));
                t->external = (int32_t)next;
                changed = true;
            }
            char item[160];
            snprintf(item, sizeof item, "%s.new", key);
            ed_kui_anchor(item);
            igEndCombo();
        }
        ed_kui_anchor(key);
    } else if (kind == 3) {
        row("  point");
        snprintf(key, sizeof key, "%s.point", an);
        bool c = vec3_field(key, &t->point);
        track_edit(a, c, "Edit constraint target");
    }
    return changed;
}

static void constraint_ui(EdAnim *a, uint32_t ci, const KlySkeleton *skel, int *remove) {
    EdRigState *r = &a->rig;
    KlyConstraint *c = &r->work.constraints.data[ci];
    char an[96], hdr[160];
    snprintf(hdr, sizeof hdr, "%u  %s  on %s###con%u", ci, con_types[c->type % KLY_CON_COUNT],
             c->owner < kly_skeleton_bone_count(skel) ? kly_skeleton_bone(skel, c->owner)->name : "?", ci);
    snprintf(an, sizeof an, "rig.con.%u", ci);
    bool open = igTreeNodeEx_Str(hdr, ImGuiTreeNodeFlags_DefaultOpen);
    ed_kui_anchor(an);
    if (!open) return;
    igPushID_Int((int)ci);
    char key[128];
    if (kui_props_begin("con")) {
        row("type");
        int type = (int)c->type;
        snprintf(key, sizeof key, "rig.con.%u.type", ci);
        if (combo(key, &type, con_types, KLY_CON_COUNT)) {
            KlyConstraint nc = kly_constraint((KlyConstraintType)type, c->owner);
            nc.influence = c->influence;
            nc.target = c->target;
            *c = nc;
            edit_once(a, "Change constraint type");
            c = &r->work.constraints.data[ci];
        }
        row("owner");
        int32_t owner = (int32_t)c->owner;
        snprintf(key, sizeof key, "rig.con.%u.owner", ci);
        if (bone_combo(key, &owner, skel, false)) {
            c->owner = (uint32_t)owner;
            edit_once(a, "Change constraint owner");
        }
        row("influence");
        snprintf(key, sizeof key, "rig.con.%u.influence", ci);
        track_edit(a, float_field(key, &c->influence, 0.01f, 0, 1), "Edit constraint influence");
        if (uses_space(c->type)) {
            row("space");
            int sp = (int)c->space;
            snprintf(key, sizeof key, "rig.con.%u.space", ci);
            if (combo(key, &sp, space_ui, KLY_SPACE_COUNT)) {
                c->space = (uint32_t)sp;
                if (sp == KLY_SPACE_CUSTOM && !c->space_target.valid) c->space_target = (KlyConTarget){ 0, -1, 0, { 0, 0, 0 }, true };
                edit_once(a, "Change constraint space");
            }
            if (c->space == KLY_SPACE_CUSTOM) {
                row("space frame");
                snprintf(key, sizeof key, "rig.con.%u.space_target", ci);
                if (target_ui_rows(a, key, &c->space_target, skel)) edit_once(a, "Change constraint space");
            }
        }
        if (uses_target(c->type)) {
            row("target");
            snprintf(key, sizeof key, "rig.con.%u.target", ci);
            if (target_ui_rows(a, key, &c->target, skel)) edit_once(a, "Change constraint target");
        }
        switch (c->type) {
        case KLY_CON_IK: {
            row("chain length");
            int len = (int)c->ik.chain_length;
            snprintf(key, sizeof key, "rig.con.%u.chain", ci);
            bool ch = int_field(key, &len, 0, 64);
            if (ch) c->ik.chain_length = (uint32_t)len;
            track_edit(a, ch, "Edit IK chain");
            row("iterations");
            int it = (int)c->ik.iterations;
            snprintf(key, sizeof key, "rig.con.%u.iterations", ci);
            ch = int_field(key, &it, 1, 256);
            if (ch) c->ik.iterations = (uint32_t)it;
            track_edit(a, ch, "Edit IK iterations");
            row("solver");
            int so = (int)c->ik.solver;
            snprintf(key, sizeof key, "rig.con.%u.solver", ci);
            if (combo(key, &so, solver_ui, 4)) c->ik.solver = (uint32_t)so, edit_once(a, "Change IK solver");
            row("pole");
            snprintf(key, sizeof key, "rig.con.%u.pole", ci);
            if (target_ui_rows(a, key, &c->pole, skel)) edit_once(a, "Change IK pole");
            row("pole angle");
            snprintf(key, sizeof key, "rig.con.%u.pole_angle", ci);
            track_edit(a, float_field(key, &c->ik.pole_angle, 0.01f, 0, 0), "Edit IK pole angle");
            row("");
            snprintf(key, sizeof key, "rig.con.%u.stretch", ci);
            if (check(key, "stretch", &c->flags, KLY_CON_IK_STRETCH)) {
                if (c->ik.max_stretch < 1.0f) c->ik.max_stretch = 1.5f;
                edit_once(a, "Toggle IK stretch");
            }
            break;
        }
        case KLY_CON_COPY_LOCATION:
        case KLY_CON_COPY_ROTATION:
        case KLY_CON_COPY_SCALE: {
            row("axes");
            static const char *const ax[3] = { "x", "y", "z" };
            for (int k = 0; k < 3; k++) {
                if (k) igSameLine(0, 6);
                snprintf(key, sizeof key, "rig.con.%u.use_%s", ci, ax[k]);
                if (check(key, ax[k], &c->flags, KLY_CON_USE_X << k)) edit_once(a, "Toggle constraint axis");
            }
            row("invert");
            for (int k = 0; k < 3; k++) {
                if (k) igSameLine(0, 6);
                snprintf(key, sizeof key, "rig.con.%u.invert_%s", ci, ax[k]);
                if (check(key, ax[k], &c->flags, KLY_CON_INVERT_X << k)) edit_once(a, "Toggle constraint invert");
            }
            row("");
            snprintf(key, sizeof key, "rig.con.%u.offset", ci);
            if (check(key, "offset", &c->flags, KLY_CON_OFFSET)) edit_once(a, "Toggle constraint offset");
            break;
        }
        case KLY_CON_LIMIT_LOCATION:
        case KLY_CON_LIMIT_ROTATION:
        case KLY_CON_LIMIT_SCALE: {
            static const char *const ax[3] = { "x", "y", "z" };
            uint32_t lo_bit = c->type == KLY_CON_LIMIT_ROTATION ? KLY_CON_USE_X : KLY_CON_USE_MIN_X;
            row(c->type == KLY_CON_LIMIT_ROTATION ? "axes" : "use min");
            for (int k = 0; k < 3; k++) {
                if (k) igSameLine(0, 6);
                snprintf(key, sizeof key, "rig.con.%u.min_%s", ci, ax[k]);
                if (check(key, ax[k], &c->flags, lo_bit << k)) edit_once(a, "Toggle limit");
            }
            if (c->type != KLY_CON_LIMIT_ROTATION) {
                row("use max");
                for (int k = 0; k < 3; k++) {
                    if (k) igSameLine(0, 6);
                    snprintf(key, sizeof key, "rig.con.%u.max_%s", ci, ax[k]);
                    if (check(key, ax[k], &c->flags, KLY_CON_USE_MAX_X << k)) edit_once(a, "Toggle limit");
                }
            }
            row("min");
            snprintf(key, sizeof key, "rig.con.%u.min", ci);
            track_edit(a, vec3_field(key, &c->limit.min), "Edit limit");
            row("max");
            snprintf(key, sizeof key, "rig.con.%u.max", ci);
            track_edit(a, vec3_field(key, &c->limit.max), "Edit limit");
            break;
        }
        case KLY_CON_LIMIT_DISTANCE: {
            row("distance (0 = capture)");
            snprintf(key, sizeof key, "rig.con.%u.distance", ci);
            track_edit(a, float_field(key, &c->distance.distance, 0.01f, 0, 1000), "Edit limit distance");
            row("mode");
            int m = (int)c->distance.mode;
            snprintf(key, sizeof key, "rig.con.%u.mode", ci);
            if (combo(key, &m, dist_ui, 3)) c->distance.mode = (uint32_t)m, edit_once(a, "Change limit distance mode");
            break;
        }
        case KLY_CON_DAMPED_TRACK:
        case KLY_CON_TRACK_TO: {
            row("track axis");
            int t = (int)c->track.track_axis;
            snprintf(key, sizeof key, "rig.con.%u.track", ci);
            if (combo(key, &t, axis_ui, 6)) c->track.track_axis = (uint32_t)t, edit_once(a, "Change track axis");
            if (c->type == KLY_CON_TRACK_TO) {
                row("up axis");
                int u = (int)c->track.up_axis;
                snprintf(key, sizeof key, "rig.con.%u.up", ci);
                if (combo(key, &u, axis_ui, 6)) c->track.up_axis = (uint32_t)u, edit_once(a, "Change up axis");
            }
            break;
        }
        case KLY_CON_STRETCH_TO: {
            row("rest length (0 = capture)");
            snprintf(key, sizeof key, "rig.con.%u.rest_length", ci);
            track_edit(a, float_field(key, &c->stretch.rest_length, 0.01f, 0, 1000), "Edit stretch");
            row("bulge");
            snprintf(key, sizeof key, "rig.con.%u.bulge", ci);
            track_edit(a, float_field(key, &c->stretch.bulge, 0.01f, 0, 100), "Edit stretch");
            break;
        }
        case KLY_CON_CHILD_OF: {
            row("inherit");
            snprintf(key, sizeof key, "rig.con.%u.child_loc", ci);
            if (check(key, "location", &c->flags, KLY_CON_CHILD_LOC)) edit_once(a, "Toggle child of");
            igSameLine(0, 6);
            snprintf(key, sizeof key, "rig.con.%u.child_rot", ci);
            if (check(key, "rotation", &c->flags, KLY_CON_CHILD_ROT)) edit_once(a, "Toggle child of");
            igSameLine(0, 6);
            snprintf(key, sizeof key, "rig.con.%u.child_scale", ci);
            if (check(key, "scale", &c->flags, KLY_CON_CHILD_SCALE)) edit_once(a, "Toggle child of");
            break;
        }
        case KLY_CON_FOLLOW_PATH: {
            row("spline");
            snprintf(key, sizeof key, "rig.con.%u.spline", ci);
            {
                char cur[200], id[160];
                if (c->path.spline < r->work.splines.len) spline_label(a, r->work.splines.data[c->path.spline], cur, sizeof cur);
                else snprintf(cur, sizeof cur, "(setup spline %u missing)", c->path.spline);
                snprintf(id, sizeof id, "##%s", key);
                if (igBeginCombo(id, cur, ImGuiComboFlags_HeightLargest)) {
                    for (uint32_t i = 0; i < r->work.splines.len; i++) {
                        char lb[220], item[240];
                        spline_label(a, r->work.splines.data[i], lb, sizeof lb);
                        snprintf(item, sizeof item, "%s##%u", lb, i);
                        if (igSelectable_Bool(item, i == c->path.spline, 0, ed_v2(0, 0)) && i != c->path.spline) {
                            c->path.spline = i;
                            edit_once(a, "Edit follow path");
                        }
                        snprintf(item, sizeof item, "%s.%u", key, i);
                        ed_kui_anchor(item);
                    }
                    if (!r->work.splines.len) kui_text_dim("Add splines below (Follow-path splines).");
                    igEndCombo();
                }
                ed_kui_anchor(key);
            }
            row("offset");
            snprintf(key, sizeof key, "rig.con.%u.offset", ci);
            track_edit(a, float_field(key, &c->path.offset, 0.005f, 0, 1), "Edit follow path");
            row("forward axis");
            int f = (int)c->path.forward_axis;
            snprintf(key, sizeof key, "rig.con.%u.forward", ci);
            if (combo(key, &f, axis_ui, 6)) c->path.forward_axis = (uint32_t)f, edit_once(a, "Change follow path axis");
            row("up axis");
            int u = (int)c->path.up_axis;
            snprintf(key, sizeof key, "rig.con.%u.path_up", ci);
            if (combo(key, &u, axis_ui, 6)) c->path.up_axis = (uint32_t)u, edit_once(a, "Change follow path axis");
            row("");
            snprintf(key, sizeof key, "rig.con.%u.follow", ci);
            if (check(key, "follow curve", &c->flags, KLY_CON_PATH_FOLLOW)) edit_once(a, "Toggle follow path");
            igSameLine(0, 6);
            snprintf(key, sizeof key, "rig.con.%u.zone", ci);
            if (check(key, "zone frame", &c->flags, KLY_CON_PATH_ZONE)) edit_once(a, "Toggle follow path");
            break;
        }
        default: break;
        }
        kui_props_end();
    }
    snprintf(key, sizeof key, "rig.con.%u.remove", ci);
    if (kui_button("Remove constraint")) *remove = (int)ci;
    ed_kui_anchor(key);
    igPopID();
    igTreePop();
}

static void driver_ui(EdAnim *a, uint32_t di, int *remove) {
    EdRigState *r = &a->rig;
    KlyDriver *d = &r->work.drivers.data[di];
    char hdr[256], key[128];
    snprintf(hdr, sizeof hdr, "%u  %s [%u]###drv%u", di, d->path ? d->path : "", d->index, di);
    snprintf(key, sizeof key, "rig.drv.%u", di);
    bool open = igTreeNodeEx_Str(hdr, ImGuiTreeNodeFlags_DefaultOpen);
    ed_kui_anchor(key);
    if (!open) return;
    igPushID_Int((int)di + 1000);
    if (kui_props_begin("drv")) {
        row("driven channel");
        snprintf(key, sizeof key, "rig.drv.%u.path", di);
        track_edit(a, text_field(key, &d->path, 192), "Edit driver channel");
        row("index");
        int idx = (int)d->index;
        snprintf(key, sizeof key, "rig.drv.%u.index", di);
        bool ch = int_field(key, &idx, 0, 64);
        if (ch) d->index = (uint32_t)idx;
        track_edit(a, ch, "Edit driver channel");
        row("expression");
        snprintf(key, sizeof key, "rig.drv.%u.expr", di);
        track_edit(a, text_field(key, &d->expression, 256), "Edit driver expression");
        const EdRigError *err = di < r->driver_errors.len ? &r->driver_errors.data[di] : NULL;
        if (err && err->text[0]) {
            row("");
            kui_text_error("%s", err->text);
            snprintf(key, sizeof key, "rig.drv.%u.error", di);
            ed_kui_anchor(key);
        }
        for (uint32_t vi = 0; vi < d->vars.len; vi++) {
            KlyDriverVar *v = &d->vars.data[vi];
            igPushID_Int((int)vi);
            char lbl[64];
            snprintf(lbl, sizeof lbl, "var %u name", vi);
            row(lbl);
            snprintf(key, sizeof key, "rig.drv.%u.var.%u.name", di, vi);
            track_edit(a, text_field(key, &v->name, 32), "Edit driver variable");
            row("  type");
            int ty = (int)v->type;
            snprintf(key, sizeof key, "rig.drv.%u.var.%u.type", di, vi);
            if (combo(key, &ty, var_ui, 4)) v->type = (uint32_t)ty, edit_once(a, "Change driver variable");
            row(v->type == KLY_DVAR_SINGLE ? "  property path" : "  from (bone:<name> or entity)");
            snprintf(key, sizeof key, "rig.drv.%u.var.%u.path0", di, vi);
            track_edit(a, text_field(key, &v->path[0], 192), "Edit driver variable");
            if (v->type == KLY_DVAR_ROTATION_DIFF || v->type == KLY_DVAR_DISTANCE) {
                row("  to");
                snprintf(key, sizeof key, "rig.drv.%u.var.%u.path1", di, vi);
                track_edit(a, text_field(key, &v->path[1], 192), "Edit driver variable");
            }
            if (v->type == KLY_DVAR_SINGLE) {
                row("  index");
                int vx = (int)v->index;
                snprintf(key, sizeof key, "rig.drv.%u.var.%u.index", di, vi);
                bool c2 = int_field(key, &vx, 0, 64);
                if (c2) v->index = (uint32_t)vx;
                track_edit(a, c2, "Edit driver variable");
            } else if (v->type == KLY_DVAR_TRANSFORM) {
                row("  channel");
                int cc = (int)v->channel;
                snprintf(key, sizeof key, "rig.drv.%u.var.%u.channel", di, vi);
                if (combo(key, &cc, chan_ui, 9)) v->channel = (uint32_t)cc, edit_once(a, "Change driver variable");
                row("  space");
                int sp = (int)v->space;
                snprintf(key, sizeof key, "rig.drv.%u.var.%u.space", di, vi);
                if (combo(key, &sp, space_ui, KLY_SPACE_COUNT)) v->space = (uint32_t)sp, edit_once(a, "Change driver variable");
            }
            row("");
            snprintf(key, sizeof key, "rig.drv.%u.var.%u.remove", di, vi);
            if (igSmallButton("Remove variable")) {
                edit_begin(a, "Remove driver variable");
                kly_free(v->name);
                kly_free(v->path[0]);
                kly_free(v->path[1]);
                kly_vec_remove_at(&d->vars, vi);
                edit_apply(a);
                edit_end(a);
                ed_kui_anchor(key);
                igPopID();
                break;
            }
            ed_kui_anchor(key);
            igPopID();
        }
        kui_props_end();
    }
    snprintf(key, sizeof key, "rig.drv.%u.add_var", di);
    if (kui_button("Add variable")) {
        char nm[16];
        snprintf(nm, sizeof nm, "var%u", d->vars.len);
        edit_begin(a, "Add driver variable");
        kly_driver_add_var(d, nm, KLY_DVAR_SINGLE, "", NULL, 0, 0);
        edit_apply(a);
        edit_end(a);
    }
    ed_kui_anchor(key);
    kui_same_line();
    snprintf(key, sizeof key, "rig.drv.%u.remove", di);
    if (kui_button("Remove driver")) *remove = (int)di;
    ed_kui_anchor(key);
    igPopID();
    igTreePop();
}

/* A new, empty setup for the selected rig (its KlyAnimRig.setup set, one undo step). */
static void new_setup(EdAnim *a, KlyEntity e, uint64_t skel_id) {
    KlyEditor *ed = a->ed;
    uint64_t g = kly_entity_guid(ed->ecs, e);
    uint64_t id = kly_hash_combine(g ? g : e, kly_hash_cstr("rig setup")) | 1u;
    if (!library_put(a, id, skel_id, "rig {\n}\n", NULL)) return;
    const char *nm = kly_entity_name(ed->ecs, e);
    char rel[160], safe[64];
    snprintf(safe, sizeof safe, "%s", nm && nm[0] ? nm : "rig");
    for (char *p = safe; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) *p = '_';
    snprintf(rel, sizeof rel, "assets/anim/rigs/%s.kanim", safe);
    KlyStrBuf p = { 0 };
    kly_path_join(&p, ed->root, rel);
    kly_vec_push(&a->rig.files, ((EdRigFile){ id, kly_strdup(kly_sb_cstr(&p)) }));
    kly_sb_free(&p);
    mark_dirty(a, id, skel_id);
    if (ed->undo) kly_undo_set_field(ed->undo, e, KLY_ID(KlyAnimRig), "setup", &id);
    else kly_get_mut(ed->ecs, e, KlyAnimRig)->setup = id;
}

void ed_anim_rig_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->ecs) return;
    EdRigState *r = &a->rig;
    KlyEntity e = ed->selected && kly_entity_alive(ed->ecs, ed->selected) ? ed->selected : 0;
    const KlyAnimRig *rc = e ? kly_get(ed->ecs, e, KlyAnimRig) : NULL;
    if (!rc) {
        if (r->have && !r->before) work_clear(r);
        kui_text_dim("Select an entity with a rig (KlyAnimRig).");
        return;
    }
    const KlySkeleton *skel = rc->skeleton ? kly_anim_library_skeleton(a->lib, rc->skeleton) : NULL;
    if (!skel) {
        kui_text_dim("The rig's skeleton isn't in the animation library.");
        return;
    }
    if (!rc->setup || !kly_anim_library_setup(a->lib, rc->setup)) {
        kui_text_dim(rc->setup ? "Rig setup %llu isn't loaded." : "This rig has no setup.", (unsigned long long)rc->setup);
        if (kui_button_primary("New rig setup")) new_setup(a, e, rc->skeleton);
        ed_kui_anchor("rig.new");
        return;
    }
    /* follow the selection and outside changes (undo, reloads) while no gesture is open */
    if (!r->before && (!r->have || r->entity != e || r->id != rc->setup || r->skel_id != rc->skeleton ||
                       r->lib_gen != kly_anim_library_generation(a->lib)))
        work_load(a, e, rc->setup, rc->skeleton);
    if (!r->have) {
        kui_text_error("The rig setup doesn't resolve against its skeleton.");
        return;
    }
    const char *nm = kly_entity_name(ed->ecs, e);
    kui_text("%s", nm ? nm : "entity");
    kui_same_line();
    kui_text_dim("setup %llu", (unsigned long long)r->id);
    if (r->status[0]) kui_text_error("%s", r->status);
    int remove = -1;
    /* constraints */
    if (igCollapsingHeader_TreeNodeFlags("Constraints", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (uint32_t i = 0; i < r->work.constraints.len; i++) constraint_ui(a, i, skel, &remove);
        if (remove >= 0) {
            edit_begin(a, "Remove constraint");
            kly_vec_remove_at(&r->work.constraints, (uint32_t)remove);
            edit_apply(a);
            edit_end(a);
            remove = -1;
        }
        igSetNextItemWidth(180);
        combo("rig.add_con_type", &r->add_type, con_types, KLY_CON_COUNT);
        kui_same_line();
        if (kui_button("Add constraint")) {
            uint32_t owner = a->sel.active_bone >= 0 && (uint32_t)a->sel.active_bone < kly_skeleton_bone_count(skel)
                                 ? (uint32_t)a->sel.active_bone
                                 : 0;
            KlyConstraint c = kly_constraint((KlyConstraintType)r->add_type, owner);
            edit_begin(a, "Add constraint");
            kly_vec_push(&r->work.constraints, c);
            edit_apply(a);
            edit_end(a);
        }
        ed_kui_anchor("rig.add_con");
    }
    /* drivers */
    if (igCollapsingHeader_TreeNodeFlags("Drivers", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (uint32_t i = 0; i < r->work.drivers.len; i++) driver_ui(a, i, &remove);
        if (remove >= 0) {
            edit_begin(a, "Remove driver");
            kly_driver_free(&r->work.drivers.data[remove]);
            kly_vec_remove_at(&r->work.drivers, (uint32_t)remove);
            edit_apply(a);
            edit_end(a);
            remove = -1;
        }
        if (kui_button("Add driver")) {
            KlyDriver d;
            const char *bone = kly_skeleton_bone(skel, a->sel.active_bone >= 0 ? (uint32_t)a->sel.active_bone : 0)->name;
            char path[192];
            snprintf(path, sizeof path, "bone:%s.loc", bone);
            kly_driver_init(&d, path, 0, "0");
            edit_begin(a, "Add driver");
            kly_vec_push(&r->work.drivers, d);
            edit_apply(a);
            edit_end(a);
        }
        ed_kui_anchor("rig.add_drv");
    }
    /* follow-path splines */
    if (igCollapsingHeader_TreeNodeFlags("Follow-path splines", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (uint32_t i = 0; i < r->work.splines.len; i++) {
            igPushID_Int((int)i + 5000);
            uint64_t id = r->work.splines.data[i];
            const KlySpline *sp = kly_anim_library_spline(a->lib, id);
            char key[64];
            snprintf(key, sizeof key, "rig.spline.%u", i);
            char cur[200];
            spline_label(a, id, cur, sizeof cur);
            igSetNextItemWidth(260);
            if (igBeginCombo("##spl", cur, ImGuiComboFlags_HeightLargest)) {
                for (uint32_t k = 0; k < kly_anim_library_spline_count(a->lib); k++) {
                    uint64_t lid = kly_anim_library_spline_id_at(a->lib, k);
                    char lb[220], item[240];
                    spline_label(a, lid, lb, sizeof lb);
                    snprintf(item, sizeof item, "%s##%u", lb, k);
                    if (igSelectable_Bool(item, lid == id, 0, ed_v2(0, 0)) && lid != id) {
                        r->work.splines.data[i] = lid;
                        edit_once(a, "Change follow-path spline");
                    }
                    snprintf(item, sizeof item, "%s.%u", key, k);
                    ed_kui_anchor(item);
                }
                if (!kly_anim_library_spline_count(a->lib)) kui_text_dim("No .kspline in the project's assets.");
                igEndCombo();
            }
            ed_kui_anchor(key);
            kui_same_line();
            if (sp) kui_text_dim("%.2f m", (double)kly_spline_length(sp));
            else kui_text_error("not in the library");
            kui_same_line();
            if (igSmallButton("Remove")) {
                edit_begin(a, "Remove follow-path spline");
                kly_vec_remove_at(&r->work.splines, i);
                edit_apply(a);
                edit_end(a);
                igPopID();
                break;
            }
            igPopID();
        }
        if (kui_button("Add spline")) {
            edit_begin(a, "Add follow-path spline");
            kly_vec_push(&r->work.splines, 0ull);
            edit_apply(a);
            edit_end(a);
        }
        ed_kui_anchor("rig.add_spline");
    }
    /* external targets: the names constraints' external slots read */
    if (igCollapsingHeader_TreeNodeFlags("External targets", ImGuiTreeNodeFlags_DefaultOpen)) {
        kui_text_dim("A named target follows that entity; an unnamed one is set by game code (kly_anim_set_target).");
        if (kui_props_begin("rig.targets")) {
            for (uint32_t i = 0; i < r->work.targets.len; i++) {
                igPushID_Int((int)i + 7000);
                char key[64], label[32];
                snprintf(label, sizeof label, "target %u", i);
                row(label);
                snprintf(key, sizeof key, "rig.target.%u", i);
                bool c = text_field(key, &r->work.targets.data[i], 200);
                track_edit(a, c, "Edit target name");
                uint64_t pick = target_entity(a, r->work.targets.data[i]);
                snprintf(key, sizeof key, "rig.target.%u.entity", i);
                if (kui_prop_entity("  entity", &pick, NULL) && target_pick(a, i, (KlyEntity)pick)) edit_once(a, "Pick target entity");
                ed_kui_anchor(key);
                kui_prop_label("", NULL);
                snprintf(key, sizeof key, "rig.target.%u.remove", i);
                bool drop = igSmallButton("Remove target");
                ed_kui_anchor(key);
                igPopID();
                if (drop) {
                    /* later slots move down, so constraints follow them */
                    edit_begin(a, "Remove external target");
                    kly_free(r->work.targets.data[i]);
                    kly_vec_remove_at(&r->work.targets, i);
                    kly_vec_foreach(KlyConstraint, cc, &r->work.constraints) {
                        KlyConTarget *ts[3] = { &cc->target, &cc->space_target, &cc->pole };
                        for (int k = 0; k < 3; k++) {
                            if (ts[k]->external > (int32_t)i) ts[k]->external--;
                            else if (ts[k]->external == (int32_t)i) ts[k]->valid = false, ts[k]->external = -1;
                        }
                    }
                    edit_apply(a);
                    edit_end(a);
                    break;
                }
            }
            kui_props_end();
        }
        if (kui_button("Add target")) {
            edit_begin(a, "Add external target");
            kly_vec_push(&r->work.targets, kly_strdup(""));
            edit_apply(a);
            edit_end(a);
        }
        ed_kui_anchor("rig.add_target");
    }
    /* a drag released outside the widget that started it */
    if (r->before && !igIsAnyItemActive()) edit_end(a);
}

/* ---- headless API (tests, scripts) ---- */

bool ed_anim_rig_pick_target(KlyEditor *ed, uint32_t index, KlyEntity e) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->rig.have) return false;
    edit_begin(a, "Pick target entity");
    bool ok = target_pick(a, index, e);
    if (ok) edit_apply(a);
    edit_end(a);
    return ok;
}

KlyEntity ed_anim_rig_target_entity(KlyEditor *ed, uint32_t index) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->rig.have || index >= a->rig.work.targets.len) return KLY_ENTITY_NULL;
    return target_entity(a, a->rig.work.targets.data[index]);
}

bool ed_anim_rig_edit(KlyEditor *ed, const char *label, bool (*fn)(KlyRigSetup *s, void *user), void *user) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->rig.have) return false;
    edit_begin(a, label);
    bool changed = fn(&a->rig.work, user);
    if (changed) edit_apply(a);
    edit_end(a);
    return changed;
}
