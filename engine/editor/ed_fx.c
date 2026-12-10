/* Klytotech editor — the Effects panel: shift effects (.kfx).
 *
 * One effect is open at a time, as a KlyShiftFx (fixed size, so undo keeps
 * whole copies: before and after of each gesture). It is unsaved when its
 * text differs from the text last read or written; Save (docs scope) and
 * Save All write it. Paths are relative to assets/ like every asset path
 * ("fx/shift_death.kfx").
 *
 * Preview blends the viewport's scene into the empty sky with the effect
 * (ed_scene_gpu.c draws the second view and the composite): the effect's
 * composite at its "t" curve, looping over its duration or held at a
 * scrubbed time, with the `post` of the viewport's world on the scene and
 * the post of another world (the first) on the sky it shifts into, as the
 * runtime applies them. The camera follows the effect's "shake" and "fov"
 * curves as the game's does (kly_shift_fx_camera), and each cue fires when
 * the preview passes it: its name shows in the panel and, when it names an
 * audio asset, its sound plays through the host's mixer
 * (KlyEditorDesc.audio), as the runtime plays them.
 *
 * Undo of a change to an effect that isn't open opens it; the open one's
 * unsaved changes are put aside (the stash) and come back when it is
 * opened again. Stashed effects count as unsaved, Save writes them, and
 * Discard in the open-effect prompt drops them with the open one's. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/audio.h"
#include "kly/editor_links.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/world.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>

typedef struct FxStash {
    char path[256];
    KlyShiftFx fx;
    KlyStrBuf saved;
} FxStash;

struct EdFx {
    bool open;
    char path[256];            /* relative to assets/ */
    KlyShiftFx fx;
    KlyStrBuf saved;           /* the text on disk */
    /* the gesture in progress (widgets being dragged) */
    bool gesture;
    KlyShiftFx before;
    /* preview */
    bool preview;
    float scrub;               /* < 0: loop */
    float time;
    float u;                   /* this frame's */
    float prev_u;              /* last frame's (< 0: none yet): cues between them fire */
    uint32_t cues_fired;
    char last_cue[64];
    float cue_shown;           /* seconds the last cue's name stays in the panel */
    /* cue sounds: clips made from the assets' cooked files */
    KlyVec(uint64_t) sound_assets;
    KlyVec(uint64_t) sound_clips;
    KlyVec(KlyMappedFile) sound_files;
    char new_name[64];
    uint32_t list_frame;
    KlyVec(FxStash) stash;     /* unsaved effects put aside by undo */
};

static EdFx *state(KlyEditor *ed) {
    if (!ed->fx) {
        ed->fx = KLY_NEW(EdFx);
        ed->fx->scrub = -1.0f;
        snprintf(ed->fx->new_name, sizeof ed->fx->new_name, "shift_new");
    }
    return ed->fx;
}

static void sounds_free(KlyEditor *ed, EdFx *s) {
    KlyAudio *au = ed->desc.audio;
    kly_vec_foreach(uint64_t, c, &s->sound_clips) if (au && *c) kly_audio_clip_release(au, (KlyAudioClip)*c);
    kly_vec_foreach(KlyMappedFile, f, &s->sound_files) kly_cooked_unmap(f);
    kly_vec_free(&s->sound_assets);
    kly_vec_free(&s->sound_clips);
    kly_vec_free(&s->sound_files);
}

static void stash_remove(EdFx *s, uint32_t i) {
    kly_sb_free(&s->stash.data[i].saved);
    kly_vec_remove_at(&s->stash, i);
}

static void stash_clear(EdFx *s) {
    while (s->stash.len) stash_remove(s, s->stash.len - 1);
    kly_vec_free(&s->stash);
}

static int stash_find(const EdFx *s, const char *rel) {
    for (uint32_t i = 0; i < s->stash.len; i++)
        if (strcmp(s->stash.data[i].path, rel) == 0) return (int)i;
    return -1;
}

void ed_fx_free(KlyEditor *ed) {
    if (!ed->fx) return;
    stash_clear(ed->fx);
    sounds_free(ed, ed->fx);
    kly_sb_free(&ed->fx->saved);
    kly_free(ed->fx);
    ed->fx = NULL;
}

static void fx_text(const KlyShiftFx *fx, KlyStrBuf *out) {
    kly_sb_clear(out);
    if (fx->builtin == KLY_FX_CUSTOM && !fx->composite[0]) {
        /* custom with no shader typed yet: saved as "custom", still custom */
        KlyShiftFx c = *fx;
        snprintf(c.composite, sizeof c.composite, "%s", kly_fx_composite_name(KLY_FX_CUSTOM));
        kly_shift_fx_write(&c, out);
        return;
    }
    kly_shift_fx_write(fx, out);
}

static bool abs_path(KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    if (!ed->project || !rel[0]) return false;
    KlyStrBuf a = { 0 };
    kly_path_join(&a, ed->root, "assets");
    kly_path_join(out, kly_sb_cstr(&a), rel);
    kly_sb_free(&a);
    return true;
}

bool kly_editor_effect_unsaved(const KlyEditor *ed) {
    const EdFx *s = ed->fx;
    if (!s || !s->open) return false;
    KlyStrBuf t = { 0 };
    fx_text(&s->fx, &t);
    bool d = t.len != s->saved.len || memcmp(t.data, s->saved.data, t.len) != 0;
    kly_sb_free(&t);
    return d;
}

uint32_t ed_fx_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    uint32_t n = 0;
    if (kly_editor_effect_unsaved(ed)) {
        if (names) {
            if (names->len) kly_sb_append_char(names, '\n');
            kly_sb_appendf(names, "assets/%s", ed->fx->path);
        }
        n++;
    }
    if (ed->fx)
        kly_vec_foreach(FxStash, st, &ed->fx->stash) {
            if (names) {
                if (names->len) kly_sb_append_char(names, '\n');
                kly_sb_appendf(names, "assets/%s", st->path);
            }
            n++;
        }
    return n;
}

static bool write_fx(KlyEditor *ed, const char *rel, const KlyShiftFx *fx, KlyStrBuf *text_out) {
    KlyStrBuf full = { 0 }, text = { 0 };
    bool ok = false;
    if (abs_path(ed, rel, &full)) {
        fx_text(fx, &text);
        KlyStr dir = kly_path_dirname(kly_str(kly_sb_cstr(&full)));
        char d[1024];
        snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
        kly_fs_mkdirs(d);
        ok = kly_fs_write(kly_sb_cstr(&full), text.data, text.len);
        if (ok) ed_files_synced(ed, kly_sb_cstr(&full));
        if (ok && text_out) {
            kly_sb_clear(text_out);
            kly_sb_append(text_out, (KlyStr){ text.data, text.len });
        }
    }
    kly_sb_free(&full);
    kly_sb_free(&text);
    return ok;
}

/* Writes the stashed effects (put aside by undo); those written leave the stash. */
static bool save_stash(KlyEditor *ed, EdFx *s) {
    bool ok = true;
    for (uint32_t i = s->stash.len; i-- > 0;) {
        if (write_fx(ed, s->stash.data[i].path, &s->stash.data[i].fx, NULL)) {
            stash_remove(s, i);
        } else {
            ed_console_add(ed, KLY_LOG_ERROR, "Couldn't write the effect");
            ok = false;
        }
    }
    return ok;
}

bool kly_editor_effect_save(KlyEditor *ed) {
    EdFx *s = ed->fx;
    if (!s) return true;
    bool stashed = s->stash.len != 0;
    bool ok = save_stash(ed, s);
    if (!s->open || !kly_editor_effect_unsaved(ed)) {
        KlyAssetDb *db = stashed ? kly_editor_assets(ed) : NULL;
        if (db) kly_assets_scan(db);
        return ok;
    }
    if (!write_fx(ed, s->path, &s->fx, &s->saved)) {
        ed_console_add(ed, KLY_LOG_ERROR, "Couldn't write the effect");
        return false;
    }
    KlyAssetDb *db = kly_editor_assets(ed);
    if (db) kly_assets_scan(db);
    return ok;
}

bool ed_fx_save(KlyEditor *ed) { return kly_editor_effect_save(ed); }

bool kly_editor_open_effect(KlyEditor *ed, uint64_t guid, const char *path) {
    if (!ed->project) return false;
    char rel[256] = { 0 };
    if (guid) {
        KlyAssetInfo info;
        KlyAssetDb *db = kly_editor_assets(ed);
        if (!db || !kly_assets_info(db, guid, &info)) return false;
        snprintf(rel, sizeof rel, "%s", info.path);
    } else if (path) {
        snprintf(rel, sizeof rel, "%s", path);
    }
    if (!rel[0]) return false;
    EdFx *s = state(ed);
    if (s->open && strcmp(s->path, rel) != 0 && kly_editor_effect_unsaved(ed)) {
        ed_prompt_open_effect(ed, rel); /* Save / Discard / Cancel, then opens it */
        return false;
    }
    KlyStrBuf full = { 0 }, err = { 0 };
    abs_path(ed, rel, &full);
    KlyShiftFx fx;
    bool ok = kly_shift_fx_load(kly_sb_cstr(&full), &fx, &err);
    if (!ok) {
        ed_toast(ed, "Couldn't read %s: %s", rel, kly_sb_cstr(&err));
    } else {
        s->open = true;
        snprintf(s->path, sizeof s->path, "%s", rel);
        s->fx = fx;
        s->gesture = false;
        fx_text(&s->fx, &s->saved); /* the baseline: the file as this writer writes it */
        s->time = 0;
        int k = stash_find(s, rel);
        if (k >= 0) { /* its unsaved changes, put aside by undo, come back */
            s->fx = s->stash.data[k].fx;
            kly_sb_clear(&s->saved);
            kly_sb_append(&s->saved, kly_sb_str(&s->stash.data[k].saved));
            stash_remove(s, (uint32_t)k);
        }
    }
    kly_sb_free(&full);
    kly_sb_free(&err);
    return ok;
}

bool ed_fx_open_replacing(KlyEditor *ed, const char *rel) {
    EdFx *s = state(ed);
    s->open = false;
    stash_clear(s); /* Discard: the stashed changes listed with the open one's go too */
    return kly_editor_open_effect(ed, 0, rel);
}

bool kly_editor_new_effect(KlyEditor *ed, const char *name, uint64_t *guid) {
    if (guid) *guid = 0;
    if (!ed->project || !name || !name[0]) return false;
    char clean[64];
    uint32_t n = 0;
    for (const char *p = name; *p && n + 1 < sizeof clean; p++)
        clean[n++] = isalnum((unsigned char)*p) || *p == '-' ? (char)tolower((unsigned char)*p) : '_';
    clean[n] = 0;
    char rel[128];
    snprintf(rel, sizeof rel, "fx/%s.kfx", clean);
    KlyStrBuf full = { 0 };
    abs_path(ed, rel, &full);
    bool exists = kly_fs_exists(kly_sb_cstr(&full));
    kly_sb_free(&full);
    if (exists) {
        ed_toast(ed, "assets/%s already exists", rel);
        return false;
    }
    KlyShiftFx fx;
    kly_shift_fx_builtin(KLY_FX_DISSOLVE, &fx);
    fx.duration_s = 1.0f;
    if (!write_fx(ed, rel, &fx, NULL)) return false;
    KlyAssetDb *db = kly_editor_assets(ed);
    if (db) kly_assets_scan(db);
    if (guid && db) *guid = kly_assets_find(db, rel);
    EdFx *s = state(ed);
    if (s->open && kly_editor_effect_unsaved(ed)) kly_editor_effect_save(ed); /* don't lose the open one */
    s->open = false;
    bool ok = kly_editor_open_effect(ed, 0, rel);
    if (ok) ed_toast(ed, "New effect assets/%s", rel);
    return ok;
}

const KlyShiftFx *kly_editor_effect(const KlyEditor *ed, const char **path) {
    if (!ed->fx || !ed->fx->open) return NULL;
    if (path) *path = ed->fx->path;
    return &ed->fx->fx;
}

/* ---- undo: whole effects ---- */

typedef struct FxCmd {
    KlyEditor *ed;
    char path[256];
    KlyShiftFx before, after;
} FxCmd;

static void fx_apply(FxCmd *c, const KlyShiftFx *v) {
    EdFx *s = c->ed->fx;
    if (!s) return;
    if (!s->open || strcmp(s->path, c->path) != 0) {
        /* another effect is open: bring this one back first, putting the
         * open one's unsaved changes aside until it is opened again */
        if (s->open && kly_editor_effect_unsaved(c->ed)) {
            int k = stash_find(s, s->path);
            if (k >= 0) stash_remove(s, (uint32_t)k);
            FxStash st = { .fx = s->fx };
            snprintf(st.path, sizeof st.path, "%s", s->path);
            kly_sb_append(&st.saved, kly_sb_str(&s->saved));
            kly_vec_push(&s->stash, st);
        }
        s->open = false;
        if (!kly_editor_open_effect(c->ed, 0, c->path)) return;
    }
    s->fx = *v;
    s->gesture = false;
}
static void fx_redo(void *d) { fx_apply(d, &((FxCmd *)d)->after); }
static void fx_undo(void *d) { fx_apply(d, &((FxCmd *)d)->before); }

static void push_edit(KlyEditor *ed, const KlyShiftFx *before, const KlyShiftFx *after) {
    FxCmd *c = KLY_NEW(FxCmd);
    c->ed = ed;
    snprintf(c->path, sizeof c->path, "%s", ed->fx->path);
    c->before = *before;
    c->after = *after;
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Edit effect", .redo = fx_redo, .undo = fx_undo, .free = kly_free,
                                                   .data = c });
}

bool kly_editor_effect_set(KlyEditor *ed, const KlyShiftFx *fx) {
    EdFx *s = ed->fx;
    if (!s || !s->open || !ed->undo) return false;
    KlyShiftFx before = s->fx;
    s->fx = *fx;
    s->gesture = false;
    push_edit(ed, &before, fx);
    return true;
}

/* ---- preview ---- */

void kly_editor_effect_preview(KlyEditor *ed, bool on, float u) {
    EdFx *s = state(ed);
    s->preview = on;
    s->scrub = u;
    s->time = 0;
    s->prev_u = -1.0f;
}

static float preview_u(const EdFx *s) {
    if (s->scrub >= 0) return KLY_MIN(s->scrub, 1.0f);
    float d = s->fx.duration_s > 0 ? s->fx.duration_s : 1.0f;
    float cycle = d + 0.6f; /* a moment at the end before it starts again */
    float t = fmodf(s->time, cycle);
    return KLY_MIN(t / d, 1.0f);
}

/* A cue's sound: the name is an audio asset's path under assets/, with or
 * without its extension (the runtime's rule); a name that is none (an event
 * for scripts) plays nothing. */
static void play_cue(KlyEditor *ed, EdFx *s, const char *name) {
    KlyAudio *au = ed->desc.audio;
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!au || !db || !name[0]) return;
    KlyAssetRef a = kly_assets_find(db, name);
    static const char *const exts[] = { ".wav", ".ogg", ".mp3", ".flac" };
    char path[96];
    for (uint32_t i = 0; !a && i < KLY_ARRAY_COUNT(exts); i++) {
        snprintf(path, sizeof path, "%s%s", name, exts[i]);
        a = kly_assets_find(db, path);
    }
    if (!a) return;
    KlyAudioClip clip = 0;
    for (uint32_t i = 0; i < s->sound_assets.len; i++)
        if (s->sound_assets.data[i] == (uint64_t)a) clip = (KlyAudioClip)s->sound_clips.data[i];
    if (!clip) {
        KlyMappedFile f;
        if (!kly_assets_map(db, a, &f)) return;
        clip = kly_audio_clip_from_cooked(au, f.data, f.size);
        kly_vec_push(&s->sound_assets, (uint64_t)a);
        kly_vec_push(&s->sound_clips, (uint64_t)clip);
        kly_vec_push(&s->sound_files, f);
    }
    if (clip) kly_audio_play(au, &(KlyAudioPlayDesc){ .clip = clip, .volume = 1.0f });
}

/* The cues between last frame's u and this one's, in order (a loop that
 * wrapped fires the rest of the last pass, then the start of this one). */
static void fire_cues(KlyEditor *ed, EdFx *s, float from, float to) {
    for (int pass = 0; pass < 2; pass++) {
        float lo = pass == 0 ? from : -1.0f, hi = pass == 0 ? (to < from ? 2.0f : to) : (to < from ? to : -2.0f);
        for (uint32_t i = 0; i < s->fx.cue_count; i++) {
            const KlyFxCue *c = &s->fx.cues[i];
            if (!(c->at > lo && c->at <= hi)) continue;
            s->cues_fired++;
            snprintf(s->last_cue, sizeof s->last_cue, "%s", c->name);
            s->cue_shown = 0.75f;
            play_cue(ed, s, c->name);
        }
    }
}

void ed_fx_update(KlyEditor *ed, float dt) {
    EdFx *s = ed->fx;
    if (s) s->cue_shown = KLY_MAX(s->cue_shown - dt, 0.0f);
    if (!s || !s->open || !s->preview) {
        if (s) s->prev_u = -1.0f;
        return;
    }
    s->time += dt; // determinism: editor preview clock (presentation only)
    s->u = preview_u(s);
    /* a cue at 0 fires as the blend starts: the first frame comes from below it */
    float from = s->prev_u < 0 ? -1.0f : s->prev_u;
    if (s->u != from) fire_cues(ed, s, from, s->u);
    s->prev_u = s->u;
}

uint32_t kly_editor_effect_preview_cues(const KlyEditor *ed, const char **last) {
    const EdFx *s = ed->fx;
    if (last) *last = s ? s->last_cue : "";
    return s ? s->cues_fired : 0;
}

/* The preview's seconds into the blend: the shake's noise runs on them. */
static double preview_seconds(const EdFx *s) {
    float d = s->fx.duration_s > 0 ? s->fx.duration_s : 1.0f;
    return (double)preview_u(s) * d;
}

bool kly_editor_effect_preview_camera(const KlyEditor *ed, float *fov_offset_deg, KlyQuat *shake) {
    const EdFx *s = ed->fx;
    if (!s || !s->open || !s->preview) return false;
    KlyShiftBlend b;
    kly_shift_fx_blend(&s->fx, preview_u(s), &b);
    KlyQuat q = kly_quat_identity();
    kly_shift_fx_camera(&b, preview_seconds(s), NULL, &q);
    if (fov_offset_deg) *fov_offset_deg = b.fov_offset_deg;
    if (shake) *shake = q;
    return true;
}

bool kly_editor_effect_preview_blend(const KlyEditor *ed, float *u, float *t) {
    const EdFx *s = ed->fx;
    if (!s || !s->open || !s->preview) return false;
    float uu = preview_u(s);
    if (u) *u = uu;
    if (t) *t = kly_shift_fx_eval(&s->fx, "t", uu, uu);
    return true;
}

bool ed_fx_scene(KlyEditor *ed, EdScene *scene) {
    scene->fx_preview = false;
    EdFx *s = ed->fx;
    if (!s || !s->open || !s->preview || ed_play_running(ed)) return false;
    kly_shift_fx_blend(&s->fx, preview_u(s), &scene->fx_blend);
    scene->fx_blend.shader = s->fx.composite;
    /* the camera curves, as the game's camera takes them: the field of
     * view widened or narrowed, the view shaken */
    double fov = (double)ed->vp.cam.fov_y * (180.0 / KLY_PI);
    KlyQuat rot = scene->cam_rot;
    kly_shift_fx_camera(&scene->fx_blend, preview_seconds(s), &fov, &rot);
    if (scene->fx_blend.fov_offset_deg != 0) {
        float aspect = ed->vp.h > 0 ? ed->vp.w / ed->vp.h : 1.0f;
        scene->proj = kly_mat4_perspective((float)(fov * KLY_DEG2RAD), aspect, 0.1f, 4000.0f);
    }
    if (scene->fx_blend.shake != 0) {
        scene->cam_rot = rot;
        KlyVec3 fwd = kly_quat_rotate(rot, kly_v3(0, 0, -1)), up = kly_quat_rotate(rot, kly_v3(0, 1, 0));
        scene->view = kly_mat4_look_at(scene->cam_pos, kly_v3_add(scene->cam_pos, fwd), up);
    }
    /* the scene is the viewport's world; the sky stands in for another */
    const char *here = ed->zones.world ? kly_world_key(ed->zones.world) : "";
    scene->fx_blend.from_post = scene->fx_blend.to_post = NULL;
    for (uint32_t i = 0; i < s->fx.post_count; i++) {
        const KlyFxPost *p = &s->fx.post[i];
        if (!strcmp(p->world, here)) {
            if (!scene->fx_blend.from_post) scene->fx_blend.from_post = p;
        } else if (!scene->fx_blend.to_post) {
            scene->fx_blend.to_post = p;
        }
    }
    scene->fx_preview = true;
    return true;
}

/* ---- the panel ---- */

typedef struct FxList {
    KlyVec(uint64_t) ids;
    KlyVec(char *) names;
} FxList;
static uint32_t fl_count(void *u) { return ((FxList *)u)->ids.len; }
static const char *fl_name(void *u, uint32_t i) { return ((FxList *)u)->names.data[i]; }
static uint64_t fl_id(void *u, uint32_t i) { return ((FxList *)u)->ids.data[i]; }

static void list_effects(KlyEditor *ed, FxList *l) {
    KlyAssetDb *db = kly_editor_assets(ed);
    for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        if (!kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kfx")) continue;
        kly_vec_push(&l->ids, info.ref);
        kly_vec_push(&l->names, kly_strdup(info.path));
    }
}
static void list_free(FxList *l) {
    kly_vec_foreach(char *, n, &l->names) kly_free(*n);
    kly_vec_free(&l->names);
    kly_vec_free(&l->ids);
}

static const char *const g_composites[] = { "crossfade", "dissolve", "radial-wipe", "heat-haze", "custom" };
static const char *const g_interps[] = { "linear", "step", "smooth" };

static bool float_row(const char *label, float *v, double speed, double lo, double hi, const char *units) {
    double d = *v;
    if (!kui_prop_float(label, &d, speed, lo, hi, units)) return false;
    *v = (float)d;
    return true;
}

/* A curve: plot, then its keys (time, value, interp, remove), Add key. */
static bool curve_editor(KlyEditor *ed, KlyShiftFx *fx, uint32_t ci, bool *removed) {
    KlyCurve c = fx->curves[ci];
    bool ch = false;
    igPushID_Int((int)ci);
    float plot[48];
    for (int i = 0; i < 48; i++) plot[i] = kly_curve_eval(&c, (float)i / 47.0f);
    char title[96];
    snprintf(title, sizeof title, KUI_ICON_CHART " %s", c.name);
    bool open = igTreeNodeEx_Str(title, ImGuiTreeNodeFlags_DefaultOpen);
    char an[96];
    snprintf(an, sizeof an, "fx.curve.%s", c.name);
    ed_kui_anchor(an);
    igSameLine(0, 8);
    if (igSmallButton(KUI_ICON_TRASH)) *removed = true;
    if (open) {
        igPlotLines_FloatPtr("##plot", plot, 48, 0, NULL, FLT_MAX, FLT_MAX, ed_v2(igGetContentRegionAvail().x, 48), sizeof(float));
        if (igBeginTable("keys", 4, ImGuiTableFlags_SizingStretchSame, ed_v2(0, 0), 0)) {
            int del = -1;
            for (uint32_t k = 0; k < c.key_count; k++) {
                igPushID_Int((int)k);
                igTableNextRow(0, 0);
                igTableSetColumnIndex(0);
                igSetNextItemWidth(-1);
                ch |= igDragFloat("##time", &c.keys[k].time, 0.005f, 0.0f, 1.0f, "at %.3f", 0);
                snprintf(an, sizeof an, "fx.curve.%s.key%u.time", c.name, k);
                ed_kui_anchor(an);
                igTableSetColumnIndex(1);
                igSetNextItemWidth(-1);
                ch |= igDragFloat("##value", &c.keys[k].value, 0.01f, 0, 0, "%.3f", 0);
                snprintf(an, sizeof an, "fx.curve.%s.key%u.value", c.name, k);
                ed_kui_anchor(an);
                igTableSetColumnIndex(2);
                igSetNextItemWidth(-1);
                int ip = (int)KLY_MIN(c.keys[k].interp, 2u);
                if (igCombo_Str_arr("##interp", &ip, g_interps, 3, -1)) {
                    c.keys[k].interp = (uint32_t)ip;
                    ch = true;
                }
                igTableSetColumnIndex(3);
                if (igSmallButton(KUI_ICON_TRASH)) del = (int)k;
                igPopID();
            }
            igEndTable();
            if (del >= 0) {
                for (uint32_t k = (uint32_t)del; k + 1 < c.key_count; k++) c.keys[k] = c.keys[k + 1];
                c.key_count--;
                ch = true;
            }
        }
        if (c.key_count < KLY_FX_MAX_KEYS && kui_button(KUI_ICON_PLUS " Key")) {
            float t = c.key_count ? KLY_MIN(c.keys[c.key_count - 1].time + 0.25f, 1.0f) : 0.0f;
            c.keys[c.key_count++] = (KlyCurveKey){ t, kly_curve_eval(&c, t), KLY_CURVE_LINEAR };
            ch = true;
        }
        snprintf(an, sizeof an, "fx.curve.%s.add_key", c.name);
        ed_kui_anchor(an);
        igTreePop();
    }
    igPopID();
    if (ch) kly_shift_fx_set_curve(fx, &c); /* sorts the keys */
    (void)ed;
    return ch;
}

void ed_fx_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdFx *s = state(ed);
    /* which effect */
    FxList l = { 0 };
    list_effects(ed, &l);
    if (kui_props_begin("fx_file")) {
        KlyAssetDb *db = kly_editor_assets(ed);
        uint64_t cur = s->open && db ? kly_assets_find(db, s->path) : 0, v = cur;
        KuiPickSource ks = { fl_count, fl_name, fl_id, &l };
        if (kui_prop_asset("Effect", &v, &ks) && v != cur) kly_editor_open_effect(ed, v, NULL);
        ed_kui_anchor("fx.file");
        kui_props_end();
    }
    list_free(&l);
    igSetNextItemWidth(160);
    igInputText("##new_name", s->new_name, sizeof s->new_name, 0, NULL, NULL);
    ed_kui_anchor("fx.new_name");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_PLUS " New Effect")) kly_editor_new_effect(ed, s->new_name, NULL);
    ed_kui_anchor("fx.new");
    if (s->open) {
        igSameLine(0, 4);
        bool dirty = kly_editor_effect_unsaved(ed);
        if (!dirty) igBeginDisabled(true);
        if (kui_button(KUI_ICON_SAVE " Save")) kly_editor_effect_save(ed);
        ed_kui_anchor("fx.save");
        if (!dirty) igEndDisabled();
    }
    if (!s->open) {
        kui_text_dim("Pick an effect or make a new one. Shifts (and fields such as JacDeathZone.effect)\n"
                     "use effects by asset; Preview plays one over the viewport.");
        return;
    }
    kui_text_dim("assets/%s%s", s->path, kly_editor_effect_unsaved(ed) ? "  (unsaved)" : "");

    /* preview */
    igSeparator();
    if (kui_checkbox(KUI_ICON_PLAY " Preview in viewport", &s->preview)) s->time = 0;
    ed_kui_anchor("fx.preview");
    igSameLine(0, 12);
    bool loop = s->scrub < 0;
    if (kui_checkbox("Loop", &loop)) s->scrub = loop ? -1.0f : s->u;
    if (!loop) {
        igSameLine(0, 8);
        igSetNextItemWidth(160);
        igSliderFloat("##scrub", &s->scrub, 0.0f, 1.0f, "u %.2f", 0);
        ed_kui_anchor("fx.scrub");
    }
    if (s->preview) {
        float u = preview_u(s);
        kui_text_dim("u %.2f   t %.2f", u, kly_shift_fx_eval(&s->fx, "t", u, u));
        if (s->cue_shown > 0) {
            kui_same_line();
            kui_text(KUI_ICON_TAG " %s", s->last_cue);
        }
    }
    igSeparator();

    /* the effect, edited on a copy; a gesture becomes one undo step */
    KlyShiftFx e = s->fx;
    bool ch = false;
    if (kui_props_begin("fx")) {
        int64_t comp = e.builtin;
        int64_t values[] = { 0, 1, 2, 3, 4 };
        if (kui_prop_enum("Composite", &comp, g_composites, values, 5)) {
            e.builtin = (uint32_t)comp;
            /* custom keeps a shader name already typed; until one is, it is
             * saved as "custom" (not the built-in it had) */
            if (comp != KLY_FX_CUSTOM || kly_fx_composite_from_name(e.composite) != KLY_FX_CUSTOM)
                snprintf(e.composite, sizeof e.composite, "%s", kly_fx_composite_name((KlyFxComposite)comp));
            ch = true;
        }
        ed_kui_anchor("fx.composite");
        if (e.builtin == KLY_FX_CUSTOM) {
            if (kui_prop_text("Shader", e.composite, sizeof e.composite)) {
                /* a built-in's name picks that built-in; anything else (empty too) stays custom */
                if (e.composite[0]) e.builtin = (uint32_t)kly_fx_composite_from_name(e.composite);
                ch = true;
            }
            ed_kui_anchor("fx.shader");
            if (!e.composite[0] || strcmp(e.composite, kly_fx_composite_name(KLY_FX_CUSTOM)) == 0)
                kui_text_dim("Type the name of a shader in your project.");
        }
        ch |= float_row("Duration", &e.duration_s, 0.01, 0.0, 60.0, "s");
        ed_kui_anchor("fx.duration");
        kui_props_end();
    }

    kui_heading("Curves");
    kui_text_dim("\"t\" drives the composite (0 = the world left, 1 = the one arrived in); others go to\n"
                 "the composite in order; \"shake\" and \"fov\" move the camera.");
    for (uint32_t i = 0; i < e.curve_count; i++) {
        bool removed = false;
        ch |= curve_editor(ed, &e, i, &removed);
        if (removed) {
            for (uint32_t k = i; k + 1 < e.curve_count; k++) e.curves[k] = e.curves[k + 1];
            e.curve_count--;
            ch = true;
            break;
        }
    }
    static const char *const presets[] = { "t", "strength", "shake", "fov" };
    for (uint32_t p = 0; p < KLY_ARRAY_COUNT(presets); p++) {
        if (kly_shift_fx_curve(&e, presets[p]) || e.curve_count >= KLY_FX_MAX_CURVES) continue;
        char label[64], an[64];
        snprintf(label, sizeof label, KUI_ICON_PLUS " %s", presets[p]);
        if (kui_button(label)) {
            KlyCurve c = { 0 };
            snprintf(c.name, sizeof c.name, "%s", presets[p]);
            c.key_count = 2;
            bool is_t = !strcmp(presets[p], "t");
            c.keys[0] = (KlyCurveKey){ 0, 0, KLY_CURVE_SMOOTH };
            c.keys[1] = (KlyCurveKey){ 1, is_t ? 1.0f : 0.0f, KLY_CURVE_LINEAR };
            kly_shift_fx_set_curve(&e, &c);
            ch = true;
        }
        snprintf(an, sizeof an, "fx.add_curve.%s", presets[p]);
        ed_kui_anchor(an);
        igSameLine(0, 4);
    }
    igNewLine();

    kui_heading("Post (per world)");
    kui_text_dim("Applied to a world's view while the blend runs, scaled by the blend.");
    for (uint32_t i = 0; i < e.post_count; i++) {
        KlyFxPost *p = &e.post[i];
        igPushID_Int((int)i);
        char id[32];
        snprintf(id, sizeof id, "post%u", i);
        if (kui_props_begin(id)) {
            /* the world: one of the project's */
            const char *names[16];
            int64_t vals[16];
            uint32_t n = 0;
            int64_t cur = -1;
            for (uint32_t w = 0; w < kly_project_world_count(ed->project) && n < 16; w++) {
                names[n] = kly_world_key(kly_project_world_at(ed->project, w));
                if (!strcmp(names[n], p->world)) cur = n;
                vals[n] = n;
                n++;
            }
            if (cur < 0 && n < 16) {
                names[n] = p->world;
                vals[n] = n;
                cur = n++;
            }
            if (kui_prop_enum("World", &cur, names, vals, n)) {
                snprintf(p->world, sizeof p->world, "%s", names[cur]);
                ch = true;
            }
            ch |= float_row("Desaturate", &p->desaturate, 0.005, 0.0, 1.0, NULL);
            ch |= float_row("Distortion", &p->distortion, 0.005, 0.0, 1.0, NULL);
            ch |= kui_prop_color("Tint", &p->tint.x, false);
            kui_props_end();
        }
        if (igSmallButton(KUI_ICON_TRASH " Remove post")) {
            for (uint32_t k = i; k + 1 < e.post_count; k++) e.post[k] = e.post[k + 1];
            e.post_count--;
            ch = true;
            igPopID();
            break;
        }
        igPopID();
    }
    if (e.post_count < KLY_FX_MAX_POST && kui_button(KUI_ICON_PLUS " Post")) {
        KlyFxPost p = { .tint = kly_v3(1, 1, 1) };
        snprintf(p.world, sizeof p.world, "%s", ed->zones.world ? kly_world_key(ed->zones.world) : "");
        e.post[e.post_count++] = p;
        ch = true;
    }
    ed_kui_anchor("fx.add_post");

    kui_heading("Cues");
    kui_text_dim("Audio played once when the blend passes their time.");
    for (uint32_t i = 0; i < e.cue_count; i++) {
        KlyFxCue *c = &e.cues[i];
        igPushID_Int(100 + (int)i);
        igSetNextItemWidth(220);
        ch |= igInputText("##cue", c->name, sizeof c->name, 0, NULL, NULL);
        igSameLine(0, 4);
        igSetNextItemWidth(90);
        ch |= igDragFloat("##at", &c->at, 0.005f, 0.0f, 1.0f, "at %.2f", 0);
        igSameLine(0, 4);
        if (igSmallButton(KUI_ICON_TRASH)) {
            for (uint32_t k = i; k + 1 < e.cue_count; k++) e.cues[k] = e.cues[k + 1];
            e.cue_count--;
            ch = true;
            igPopID();
            break;
        }
        igPopID();
    }
    if (e.cue_count < KLY_FX_MAX_CUES && kui_button(KUI_ICON_PLUS " Cue")) {
        KlyFxCue c = { .at = 0 };
        snprintf(c.name, sizeof c.name, "sfx/");
        e.cues[e.cue_count++] = c;
        ch = true;
    }
    ed_kui_anchor("fx.add_cue");

    if (ch) {
        if (!s->gesture) {
            s->gesture = true;
            s->before = s->fx;
        }
        s->fx = e;
    }
    if (s->gesture && !igIsAnyItemActive()) {
        s->gesture = false;
        push_edit(ed, &s->before, &s->fx);
    }
}
