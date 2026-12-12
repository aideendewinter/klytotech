/* klyto-screenshots: renders the README's screenshots offscreen.
 *
 *   klyto-screenshots OUT_DIR [--example DIR] [--only NAME] [--slangc=PATH]
 *                     [--look "WORLD CELL_X EX EY EZ AX AY AZ"]
 *
 * --only takes names separated by commas, and NAME* matches by prefix.
 * TMPDIR decides where the example is copied (TMPDIR/klyto-screenshots):
 * give concurrent runs different ones.
 *
 * --look renders one extra view instead of the README's: from the eye at
 * the target (zone-local metres in the zone at cell (CELL_X, 0, 0)), saved
 * as NAME.png (--only) or look.png; for reviewing art.
 *
 * Everything is drawn by the engine itself, headless (a Vulkan device
 * without a window; lavapipe works): the example project (examples/jac,
 * copied to a temporary directory first, so its caches never land in the
 * repository) in the runtime and in the editor, and a lineup of characters
 * from the character creator. Fixed cameras, seeds and tick counts, so a
 * rerun gives the same pictures (up to the frames texture streaming
 * takes). `zig build screenshots` writes them to docs/images;
 * tools/screenshots.sh does that and keeps them small.
 *
 * --set docs renders the manual's shots instead (docs/manual/images; the
 * docs_*.c files, one per manual section, framed as images/WANTED-*.md
 * describes them).
 *
 * The editor shots set the viewport camera directly (editor internals):
 * this is a developer tool, built beside the tests. */
#include "shots.h"
#include "kly/anim.h"
#include "kly/char_creator.h"
#include "kly/character.h"
#include "kly/editor.h"
#include "kly/editor_anim.h"
#include "kly/editor_modules.h"
#include "kly/editor_shader.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/runtime.h"
#include "kly/settings.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --only: names separated by commas; a name ending in '*' matches by prefix
 * ("start-*,worlds-zones-map"). */
bool wanted(const Ctx *c, const char *name) {
    if (!c->only) return true;
    for (const char *p = c->only; *p;) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > 0 && p[n - 1] == '*' ? strncmp(name, p, n - 1) == 0 : strlen(name) == n && strncmp(name, p, n) == 0) return true;
        p += n + (end ? 1 : 0);
    }
    return false;
}

void save(Ctx *c, const char *name, const uint8_t *px, uint32_t w, uint32_t h) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.png", c->out, name);
    /* opaque: the engine's alpha channel is not meant for display */
    uint8_t *rgb = kly_alloc((size_t)w * h * 4);
    memcpy(rgb, px, (size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; ++i) rgb[i * 4 + 3] = 255;
    bool ok = kly_editor_write_png(path, rgb, w, h);
    kly_free(rgb);
    printf("%s %s\n", ok ? "wrote" : "FAILED", path);
    if (!ok) c->failed++;
}

void copy_tree(const char *src, const char *dst) {
    kly_fs_mkdirs(dst);
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        if (strcmp(*n, ".klyto") == 0 || strcmp(*n, "settings.user") == 0) continue;
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *n);
        kly_path_join(&d, dst, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d));
        } else {
            size_t size;
            char *data = kly_fs_read(kly_sb_cstr(&s), &size);
            if (data) kly_fs_write(kly_sb_cstr(&d), data, size);
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
}

/* ---- the runtime ---------------------------------------------------------------- */

KlyRuntime *runtime(Ctx *c) { return runtime_with(c, (KlyRuntimeDesc){ 0 }); }

KlyRuntime *runtime_with(Ctx *c, KlyRuntimeDesc d) {
    d.project_path = c->example;
    d.workers = 3;
    d.settings_path = "";
    d.renderer = true;
    d.cook_assets = true;
    KlyRuntime *rt = kly_runtime_create(&d);
    if (rt && !kly_runtime_renderer(rt)) {
        fprintf(stderr, "klyto-screenshots: no Vulkan device\n");
        kly_runtime_destroy(rt);
        return NULL;
    }
    /* the options screen's top preset, distant zones in full detail longer */
    KlySettings *s = rt ? kly_runtime_settings(rt) : NULL;
    if (s) {
        kly_settings_apply_preset(s, "ultra");
        kly_setting_set_float(s, "render.hlod.distance", 4.0);
        kly_setting_set_float(s, "render.foliage.density", 1.0);
    }
    return rt;
}

/* An entity in zone `cell` of `world` (zone-local position). */
KlyEntity place(KlyRuntime *rt, const char *world, KlyIVec3 cell, KlyVec3 pos, KlyQuat rot) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyWorld *w = kly_runtime_world(rt, world);
    KlyEntity e = kly_entity_new(ecs);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, kly_world_zone_at_cell(w, cell))));
    kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), kly_world_entity(w)));
    kly_set(ecs, e, KlyTransform, { pos, rot, { 1, 1, 1 } });
    return e;
}

/* View 0 looks from `eye` at `at` (zone-local, both in that zone). */
KlyEntity look(KlyRuntime *rt, const char *world, KlyIVec3 cell, const char *name, KlyVec3 eye, KlyVec3 at, float fov) {
    KlyQuat rot = kly_quat_look_rotation(kly_v3_norm(kly_v3_sub(at, eye)), kly_v3(0, 1, 0));
    KlyEntity e = place(rt, world, cell, eye, rot);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    kly_entity_set_name(ecs, e, name);
    kly_set(ecs, e, KlyCamera, { fov, 0.05f, 2000.0f });
    kly_runtime_view_follow_camera(rt, 0, name);
    return e;
}

/* Starts in `world` (the player has no body and stays out of the way). */
void start_in(KlyRuntime *rt, const char *world, KlyIVec3 cell, KlyVec3 pos) {
    kly_runtime_spawn_player(rt, &(KlyPlayerDesc){ .world = world, .zone = kly_zone_key(world, cell), .pos = pos,
                                                  .no_body = true });
    kly_runtime_settle(rt, 0);
}

void start(KlyRuntime *rt, const char *world, KlyVec3 pos) { start_in(rt, world, kly_iv3(0, 0, 0), pos); }

/* Ticks, waits for streaming, shaders and uploads, then renders a few
 * seconds of frames (HLOD bakes land, LOD cross-fades finish). */
void capture(Ctx *c, KlyRuntime *rt, const char *name, uint32_t w, uint32_t h, int ticks) {
    uint8_t *px = kly_alloc((size_t)w * h * 4);
    kly_runtime_run_ticks(rt, (uint64_t)ticks);
    kly_runtime_settle(rt, 0);
    kly_runtime_wait_shaders(rt);
    bool ok = true;
    for (int f = 0; f < 12 && ok; ++f) {
        kly_runtime_run_ticks(rt, 20);
        kly_runtime_wait_resident(rt);
        ok = kly_runtime_render_offscreen(rt, w, h, px);
    }
    /* then frames (no ticks) until texture streaming has brought in all it
     * wants: a scene with many textures (the art packs, seven characters'
     * maps) needs more frames than the ticks above give it */
    KlyRenderer *r = kly_runtime_renderer(rt);
    uint64_t last = UINT64_MAX;
    for (int f = 0, still = 0; f < 400 && ok && still < 6; ++f) {
        kly_runtime_wait_resident(rt);
        ok = kly_runtime_render_offscreen(rt, w, h, px);
        uint64_t resident, uploading;
        kly_renderer_texture_memory(r, &resident, &uploading);
        still = uploading == 0 && resident == last ? still + 1 : 0;
        last = resident;
        if (!still) kly_thread_sleep_ms(5);
    }
    if (ok) save(c, name, px, w, h);
    else c->failed++;
    /* KLY_SHOT_FRAMES=n: the mean time of n more frames (rendered and read
     * back, ticks not counted), for comparing changes */
    const char *frames = getenv("KLY_SHOT_FRAMES");
    int n = frames ? atoi(frames) : 0;
    if (ok && n > 0) {
        uint64_t total = 0;
        for (int f = 0; f < n && ok; ++f) {
            kly_runtime_run_ticks(rt, 1);
            uint64_t t0 = kly_time_ns();
            ok = kly_runtime_render_offscreen(rt, w, h, px);
            total += kly_time_ns() - t0;
        }
        printf("%s: %.2f ms per frame (%d frames at %ux%u)\n", name, (double)total / 1e6 / n, n, w, h);
    }
    kly_free(px);
}

/* The Meadow's portal up close and at an angle, so the Entrance Hall (a
 * room of another world: walls, a window, sunlight on the floor) reads
 * through it; terrain layers, the path, foliage and the hills around. */
static void shot_meadow(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(40, 0.2f, 60));
    look(rt, "Outdoors", kly_iv3(0, 0, 0), "shot_cam", kly_v3(29.2f, 1.7f, 43.8f), kly_v3(33.0f, 1.35f, 39.6f), 70.0f);
    capture(c, rt, "meadow", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* Nature: grass and flowers of the meadow up close, a grove of broadleaf
 * trees, bushes and a pine on the rise behind. */
static void shot_nature(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(40, 0.2f, 60));
    look(rt, "Outdoors", kly_iv3(0, 0, 0), "shot_cam", kly_v3(39.5f, 0.85f, 28.5f), kly_v3(50.0f, 2.4f, 17.0f), 45.0f);
    capture(c, rt, "nature", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* The Meadow's pond from its south bank, across the water towards the
 * portal: reeds and stones on the muddy shore, the copse to the left. */
static void shot_pond(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(40, 0.2f, 60));
    look(rt, "Outdoors", kly_iv3(0, 0, 0), "shot_cam", kly_v3(30.5f, 1.4f, 60.5f), kly_v3(33.0f, -0.1f, 49.0f), 60.0f);
    capture(c, rt, "pond", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* The Entrance Hall from the sitting room in its north-east corner: warm
 * lamps, the screen, the hall beyond with its portal and the window's
 * daylight. */
static void shot_hall(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Main", kly_v3(17, 0.2f, 17));
    look(rt, "Main", kly_iv3(0, 0, 0), "shot_cam", kly_v3(21.6f, 1.6f, 25.8f), kly_v3(12.0f, 1.0f, 14.0f), 70.0f);
    capture(c, rt, "hall", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* --look: one view for reviewing art */
static void shot_look(Ctx *c) {
    char world[64];
    int cx = 0;
    float e[3], a[3];
    if (sscanf(c->look, "%63s %d %f %f %f %f %f %f", world, &cx, &e[0], &e[1], &e[2], &a[0], &a[1], &a[2]) != 8) {
        fprintf(stderr, "klyto-screenshots: --look wants \"WORLD CELL_X EX EY EZ AX AY AZ\"\n");
        c->failed++;
        return;
    }
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start_in(rt, world, kly_iv3(cx, 0, 0), kly_v3(e[0], e[1], e[2]));
    look(rt, world, kly_iv3(cx, 0, 0), "shot_cam", kly_v3(e[0], e[1], e[2]), kly_v3(a[0], a[1], a[2]), 70.0f);
    capture(c, rt, c->only ? c->only : "look", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* The Meadow at golden hour, looking into the low sun: the environment's
 * time of day moved by a KlyEnvironment on the camera. */
static void shot_sky(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(40, 0.2f, 60));
    KlyEntity cam = look(rt, "Outdoors", kly_iv3(0, 0, 0), "shot_cam", kly_v3(36.0f, 1.6f, 24.0f), kly_v3(26.6f, 2.6f, 27.2f), 65.0f);
    kly_set(kly_runtime_ecs(rt), cam, KlyEnvironment, { .priority = 1, .time_of_day = 17.0f, .exposure = 1.55f });
    capture(c, rt, "sky", 1280, 720, 30);
    kly_runtime_destroy(rt);
}

/* ---- characters ---------------------------------------------------------------- */

typedef struct Person {
    float presentation, height, age, muscle, fat, tone, freckles, vitiligo;
    int undertone, hair, facial;
    float melanin, redness, gray, length;
    int glasses, hearing, limb, limb_cut;
    bool prosthetic, dyed;
    KlyVec3 dye;
    int garments[4];
    KlyVec3 colors[4];
} Person;

#define G(k) (KLY_CHAR_GARMENT_##k + 1)

/* Adults across the presentation continuum, skin tones from very light to
 * very dark, hair types, ages, builds and limb differences. */
static const Person people[] = {
    { -0.8f, 1.63f, 27, 0.3f, 0.25f, 0.12f, 0.7f, 0, KLY_CHAR_UNDERTONE_COOL, KLY_CHAR_HAIR_LONG, KLY_CHAR_FACIAL_NONE,
      0.22f, 0.95f, 0, 0.7f, KLY_CHAR_GLASSES_NONE, KLY_CHAR_HEARING_LEFT, 0, 0, false, false, { 0 },
      { G(TSHIRT), G(SKIRT), G(SHOES) }, { { 0.30f, 0.55f, 0.45f }, { 0.45f, 0.18f, 0.35f }, { 0.15f, 0.12f, 0.1f } } },
    { 0.85f, 1.80f, 68, 0.3f, 0.6f, 0.55f, 0, 0, KLY_CHAR_UNDERTONE_OLIVE, KLY_CHAR_HAIR_SHORT, KLY_CHAR_FACIAL_FULL_BEARD,
      0.5f, 0.15f, 0.75f, 0.5f, KLY_CHAR_GLASSES_RECT, KLY_CHAR_HEARING_NONE, KLY_CHAR_LEG_LEFT, KLY_CHAR_LIMB_MIDDLE, true,
      false, { 0 }, { G(LONGSLEEVE), G(SHORTS), G(SHOES) },
      { { 0.55f, 0.15f, 0.12f }, { 0.35f, 0.32f, 0.25f }, { 0.25f, 0.2f, 0.15f } } },
    { -0.2f, 1.76f, 31, 0.85f, 0.2f, 0.97f, 0, 0.55f, KLY_CHAR_UNDERTONE_NEUTRAL, KLY_CHAR_HAIR_BOX_BRAIDS, KLY_CHAR_FACIAL_NONE,
      1.0f, 0.1f, 0, 0.6f, KLY_CHAR_GLASSES_NONE, KLY_CHAR_HEARING_NONE, KLY_CHAR_ARM_RIGHT, KLY_CHAR_LIMB_MIDDLE, false,
      false, { 0 }, { G(TOP), G(PANTS), G(SHOES) },
      { { 0.95f, 0.85f, 0.3f }, { 0.12f, 0.12f, 0.16f }, { 0.9f, 0.9f, 0.88f } } },
    { 0.1f, 1.70f, 24, 0.35f, 0.3f, 0.86f, 0, 0, KLY_CHAR_UNDERTONE_WARM, KLY_CHAR_HAIR_COILY, KLY_CHAR_FACIAL_NONE,
      0.95f, 0.1f, 0, 0.5f, KLY_CHAR_GLASSES_ROUND, KLY_CHAR_HEARING_NONE, 0, 0, false, false, { 0 },
      { G(TSHIRT), G(PANTS), G(SHOES) }, { { 0.85f, 0.55f, 0.15f }, { 0.15f, 0.20f, 0.35f }, { 0.9f, 0.9f, 0.88f } } },
    { -0.55f, 1.66f, 45, 0.2f, 0.65f, 0.38f, 0, 0, KLY_CHAR_UNDERTONE_WARM, KLY_CHAR_HAIR_BUN, KLY_CHAR_FACIAL_NONE,
      0.8f, 0.2f, 0.15f, 0.5f, KLY_CHAR_GLASSES_NONE, KLY_CHAR_HEARING_NONE, 0, 0, false, false, { 0 },
      { G(LONGSLEEVE), G(PANTS), G(COAT), G(SHOES) },
      { { 0.9f, 0.88f, 0.8f }, { 0.25f, 0.22f, 0.2f }, { 0.20f, 0.35f, 0.55f }, { 0.3f, 0.18f, 0.12f } } },
    { 0.7f, 1.90f, 35, 0.6f, 0.2f, 0.72f, 0, 0, KLY_CHAR_UNDERTONE_NEUTRAL, KLY_CHAR_HAIR_LOCS, KLY_CHAR_FACIAL_SHORT_BEARD,
      0.95f, 0.1f, 0, 0.6f, KLY_CHAR_GLASSES_NONE, KLY_CHAR_HEARING_NONE, 0, 0, false, false, { 0 },
      { G(TSHIRT), G(PANTS), G(SHOES) }, { { 0.25f, 0.45f, 0.70f }, { 0.65f, 0.55f, 0.40f }, { 0.2f, 0.2f, 0.2f } } },
    { 0.0f, 1.68f, 22, 0.3f, 0.2f, 0.25f, 0.2f, 0, KLY_CHAR_UNDERTONE_OLIVE, KLY_CHAR_HAIR_PONYTAIL, KLY_CHAR_FACIAL_NONE,
      0.6f, 0.2f, 0, 0.6f, KLY_CHAR_GLASSES_NONE, KLY_CHAR_HEARING_BOTH, 0, 0, false, true, { 0.15f, 0.65f, 0.6f },
      { G(TSHIRT), G(SHORTS), G(SHOES) }, { { 0.95f, 0.95f, 0.95f }, { 0.2f, 0.45f, 0.25f }, { 0.8f, 0.2f, 0.2f } } },
};
#define PEOPLE ((int)(sizeof people / sizeof people[0]))

static void person(int i, KlyCharacter *c) {
    const Person *p = &people[i];
    kly_char_init(c);
    c->seed = 0x7265616dull + (uint64_t)i;
    c->shape.presentation = p->presentation;
    c->shape.height = p->height;
    c->shape.age = p->age;
    c->shape.muscle = p->muscle;
    c->shape.fat = p->fat;
    c->skin.tone = p->tone;
    c->skin.freckles = p->freckles;
    c->skin.vitiligo = p->vitiligo;
    c->skin.undertone = p->undertone;
    c->hair.style = p->hair;
    c->hair.facial = p->facial;
    c->hair.melanin = p->melanin;
    c->hair.redness = p->redness;
    c->hair.gray = p->gray;
    c->hair.length = p->length;
    c->hair.dyed = p->dyed;
    c->hair.dye = p->dye;
    c->accessories.glasses = p->glasses;
    c->accessories.glasses_color = kly_v3(0.12f, 0.1f, 0.1f);
    c->accessories.hearing_aids = p->hearing;
    c->accessories.hearing_aid_color = kly_v3(0.75f, 0.7f, 0.65f);
    if (p->limb_cut) {
        c->limbs[p->limb].cut = p->limb_cut;
        c->limbs[p->limb].prosthetic = p->prosthetic;
        c->limbs[p->limb].color = kly_v3(0.3f, 0.32f, 0.35f);
    }
    /* KLY_SHOT_BARE=1: no tops or coats (for reviewing the body: arms,
     * armpits, hands) */
    const char *bare = getenv("KLY_SHOT_BARE");
    for (int g = 0; g < 4 && p->garments[g]; ++g) {
        KlyCharGarmentKind k = (KlyCharGarmentKind)(p->garments[g] - 1);
        if (bare && bare[0] == '1' && (k == KLY_CHAR_GARMENT_TSHIRT || k == KLY_CHAR_GARMENT_LONGSLEEVE || k == KLY_CHAR_GARMENT_TOP ||
                                      k == KLY_CHAR_GARMENT_COAT))
            continue;
        kly_char_add_garment(c, k, p->colors[g]);
    }
    /* KLY_SHOT_HAIR="style,facial;style,facial;...": other hair for the
     * lineup's people, in order (for reviewing every style across skin
     * tones; -1 keeps a person's own) */
    const char *ov = getenv("KLY_SHOT_HAIR");
    for (int k = 0; ov && *ov && k <= i; ++k) {
        int st = -1, fa = -1, used = 0;
        if (sscanf(ov, " %d,%d%n", &st, &fa, &used) != 2) break;
        if (k == i) {
            if (st >= 0 && st < KLY_CHAR_HAIR_COUNT) c->hair.style = st;
            if (fa >= 0 && fa < KLY_CHAR_FACIAL_COUNT) c->hair.facial = fa;
        }
        ov += used;
        while (*ov == ';' || *ov == ' ') ov++;
    }
    /* KLY_SHOT_SHAPE="person:param=value,param=value;person:...": other
     * parameter values for the lineup's people (for reviewing faces across
     * features: broad noses, full lips, smooth lids, round faces, ...) */
    const char *sh = getenv("KLY_SHOT_SHAPE");
    while (sh && *sh) {
        int who = -1, used = 0;
        if (sscanf(sh, " %d:%n", &who, &used) != 1 || !used) break;
        sh += used;
        char id[48];
        float v;
        while (sscanf(sh, " %47[a-z_]=%f%n", id, &v, &used) == 2) {
            int32_t pi = kly_char_param_find(id);
            if (who == i && pi >= 0) kly_char_set(c, (uint32_t)pi, v, NULL);
            sh += used;
            if (*sh == ',') sh++;
        }
        while (*sh && *sh != ';') sh++;
        while (*sh == ';' || *sh == ' ') sh++;
    }
}

/* A relaxed stance for the lineup: the creator's idle (breathing, a weight
 * shift) with the arms lowered from the rest pose's A-shape. Keyed like the
 * creator's pose clips (character frame, identity rests). */

static void rot_key(KlyClip *c, const char *bone, float t, KlyVec3 axis, float angle) {
    char path[96];
    snprintf(path, sizeof path, "bone:%s.rot", bone);
    KlyQuat q = kly_quat_axis_angle(kly_v3_norm(axis), angle);
    float v[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; ++i) kly_fcurve_insert(&kly_clip_channel(c, path, i)->curve, kly_keyframe(t, v[i]));
}

static void stand_clip(KlyClip *out) {
    kly_clip_init(out, "stand");
    out->guid = STAND_CLIP_ID;
    out->flags = KLY_CLIP_LOOP | KLY_CLIP_IDENTITY_REST;
    out->start = 0;
    out->end = 4;
    for (int k = 0; k <= 4; ++k) {
        float t = (float)k, s = (k % 2) ? 1.0f : 0.0f;
        rot_key(out, "Spine1", t, kly_v3(1, 0, 0), -0.025f * s);
        rot_key(out, "Hips", t, kly_v3(0, 0, 1), k == 1 ? 0.02f : k == 3 ? -0.02f : 0.0f);
        rot_key(out, "LeftArm", t, kly_v3(0, 0, 1), -0.62f - 0.02f * s);
        rot_key(out, "RightArm", t, kly_v3(0, 0, 1), 0.62f + 0.02f * s);
        rot_key(out, "Head", t, kly_v3(0, 1, 0), k == 1 ? 0.05f : k == 3 ? -0.05f : 0.0f);
    }
    kly_clip_finish(out);
}

/* KLY_SHOT_POSE: every person of the lineup in one review pose instead
 * (zone-local, the arms' rest 45 degrees below horizontal): "side" the
 * left arm raised to the side (90 degrees), the right forward (90);
 * "over" both arms overhead (170); "wave" the creator's wave. */
#define REVIEW_CLIP_ID 0x7265766965ull

static void quat_key(KlyClip *c, const char *bone, float t, KlyQuat q) {
    char path[96];
    snprintf(path, sizeof path, "bone:%s.rot", bone);
    float v[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; ++i) kly_fcurve_insert(&kly_clip_channel(c, path, i)->curve, kly_keyframe(t, v[i]));
}

/* The arm turned from its rest direction onto dir (character frame). */
static KlyQuat arm_onto(bool left, KlyVec3 dir) {
    KlyVec3 rest = kly_v3_norm(kly_v3(left ? 1.0f : -1.0f, -1.0f, 0.0f));
    return kly_quat_from_to(rest, kly_v3_norm(dir));
}

static bool review_clip(const char *pose, KlyClip *out) {
    kly_clip_init(out, "review");
    out->guid = REVIEW_CLIP_ID;
    out->flags = KLY_CLIP_LOOP | KLY_CLIP_IDENTITY_REST;
    out->start = 0;
    out->end = 1;
    float s10 = 0.17365f, c10 = 0.98481f;
    KlyQuat l, r;
    if (strcmp(pose, "side") == 0) {
        l = arm_onto(true, kly_v3(1, 0, 0));
        r = arm_onto(false, kly_v3(-0.1f, 0, 1));
    } else if (strcmp(pose, "over") == 0) {
        l = arm_onto(true, kly_v3(s10, c10, 0));
        r = arm_onto(false, kly_v3(-s10, c10, 0));
    } else {
        kly_clip_free(out);
        return false;
    }
    for (int k = 0; k <= 1; ++k) {
        quat_key(out, "LeftArm", (float)k, l);
        quat_key(out, "RightArm", (float)k, r);
    }
    kly_clip_finish(out);
    return true;
}

KlyEntity character(KlyRuntime *rt, int i, KlyVec3 pos, float yaw, uint64_t clip, float t) {
    KlyEntity e = place(rt, "Outdoors", kly_iv3(0, 0, 0), pos, kly_quat_axis_angle(kly_v3(0, 1, 0), yaw));
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyCharacter ch;
    person(i, &ch);
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &ch);
    kly_char_fini(&ch);
    KlyAnimPlayer *pl = kly_ensure(ecs, e, KlyAnimPlayer);
    pl->clip = clip;
    pl->speed = 1, pl->playing = true, pl->loop = true, pl->root_bone = -1;
    pl->time = t;
    return e;
}

void pose_clips(KlyRuntime *rt) {
    KlyAnimLibrary *lib = kly_runtime_anim_library(rt);
    for (int k = 0; k < KLY_CHAR_POSE_COUNT; ++k) {
        KlyClip clip;
        kly_char_pose_clip((KlyCharPose)k, &clip);
        kly_anim_library_add_clip(lib, &clip);
        kly_clip_free(&clip);
    }
    KlyClip stand;
    stand_clip(&stand);
    kly_anim_library_add_clip(lib, &stand);
    kly_clip_free(&stand);
    const char *pose = getenv("KLY_SHOT_POSE");
    KlyClip review;
    if (pose && review_clip(pose, &review)) {
        kly_anim_library_add_clip(lib, &review);
        kly_clip_free(&review);
    }
}

/* Puts the part or wear item `id` on a character (parts first). */
static bool put_on(KlyCharacter *ch, const KlyCharLibrary *lib, const char *id) {
    if (kly_char_library_find_part(lib, id)) return kly_char_add_part(ch, lib, id);
    if (kly_char_library_find_wear(lib, id)) return kly_char_add_wear(ch, lib, id);
    return false;
}

/* The installed parts and wear on the lineup (none installed: nothing
 * changes): the library's first part on person 1 and its first clothing
 * item on person 4. KLY_SHOT_ITEMS="person:id,id;person:...": those ids
 * instead (parts or wear, for reviewing them across bodies). */
static void lineup_items(KlyRuntime *rt, const KlyEntity *people_e, int n) {
    const KlyCharLibrary *lib = kly_runtime_char_library(rt);
    if (!lib) return;
    KlyEcs *ecs = kly_runtime_ecs(rt);
    const char *items = getenv("KLY_SHOT_ITEMS");
    if (items && *items) {
        while (*items) {
            int who = -1, used = 0;
            if (sscanf(items, " %d:%n", &who, &used) != 1 || !used) break;
            items += used;
            char id[KLY_CHAR_WEAR_ID_MAX];
            while (sscanf(items, " %47[A-Za-z0-9_.-]%n", id, &used) == 1) {
                KlyCharacter *ch = who >= 0 && who < n ? kly_get_mut(ecs, people_e[who], KlyCharacter) : NULL;
                if (ch && !put_on(ch, lib, id)) fprintf(stderr, "klyto-screenshots: no part or wear '%s'\n", id);
                items += used;
                if (*items == ',') items++;
            }
            while (*items && *items != ';') items++;
            while (*items == ';' || *items == ' ') items++;
        }
        return;
    }
    if (kly_char_library_part_count(lib) && n > 1) {
        KlyCharacter *ch = kly_get_mut(ecs, people_e[1], KlyCharacter);
        if (ch) kly_char_add_part(ch, lib, kly_char_library_part(lib, 0)->id);
    }
    for (uint32_t w = 0; w < kly_char_library_wear_count(lib) && n > 4; ++w) {
        const KlyCharWearDesc *d = kly_char_library_wear(lib, w);
        if (d->kind != KLY_CHAR_WEAR_CLOTHING) continue;
        KlyCharacter *ch = kly_get_mut(ecs, people_e[4], KlyCharacter);
        if (ch) kly_char_add_wear(ch, lib, d->id);
        break;
    }
}

/* The lineup in the Meadow. */
static void shot_characters(Ctx *c) {
    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(32, 0.2f, 34));
    pose_clips(rt);
    const char *pose = getenv("KLY_SHOT_POSE");
    KlyEntity people_e[PEOPLE];
    for (int i = 0; i < PEOPLE; ++i) {
        float x = 32.0f + ((float)i - (PEOPLE - 1) * 0.5f) * 0.95f;
        uint64_t clip = i == 3 ? kly_char_pose_clip_id(KLY_CHAR_POSE_WAVE) : STAND_CLIP_ID;
        if (pose) clip = strcmp(pose, "wave") == 0 ? kly_char_pose_clip_id(KLY_CHAR_POSE_WAVE) : REVIEW_CLIP_ID;
        people_e[i] = character(rt, i, kly_v3(x, 0.0f, 30.0f), KLY_PI + 0.08f * ((float)i - 3.0f), clip, 0.13f * (float)i);
    }
    /* The character base loads in the background; until it is in,
     * characters bake as stand-ins. Waiting for it (kly_runtime_char_base
     * finishes the load) before the ticks that bake them keeps the picture
     * independent of the machine's speed and load. A sleeping wait would
     * never see it: a finished load is only taken in on a tick. */
    kly_runtime_tick(rt);
    if (!kly_runtime_char_base(rt)) {
        fprintf(stderr, "klyto-screenshots: no character base; the characters would be stand-ins\n");
        c->failed++;
        kly_runtime_destroy(rt);
        return;
    }
    lineup_items(rt, people_e, PEOPLE);
    KlyEntity cam = look(rt, "Outdoors", kly_iv3(0, 0, 0), "shot_cam", kly_v3(32.0f, 1.6f, 35.6f), kly_v3(32.0f, 1.0f, 30.0f), 42.0f);
    capture(c, rt, "characters", 1280, 720, 40);
    /* KLY_SHOT_VIEWS="name:ex,ey,ez,ax,ay,az,fov;...": more pictures of the
     * same lineup from other cameras, for reviewing art changes up close
     * (zone-local positions: person i stands at x = 32 + (i - 3) * 0.95,
     * z = 30, facing +z) */
    const char *views = getenv("KLY_SHOT_VIEWS");
    /* KLY_SHOT_SUN="x,y,z": those views with the sun from that direction
     * (towards -z from behind the lineup: backlit) */
    const char *sun = getenv("KLY_SHOT_SUN");
    float sd[3];
    if (views && sun && sscanf(sun, "%f,%f,%f", &sd[0], &sd[1], &sd[2]) == 3)
        kly_set(kly_runtime_ecs(rt), cam, KlyEnvironment, { .priority = 1, .exposure = 1.45f, .sun_direction = kly_v3(sd[0], sd[1], sd[2]) });
    while (views && *views) {
        char name[64];
        float v[7];
        int used = 0;
        if (sscanf(views, " %63[^:]:%f,%f,%f,%f,%f,%f,%f%n", name, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &used) != 8) break;
        KlyVec3 eye = kly_v3(v[0], v[1], v[2]), at = kly_v3(v[3], v[4], v[5]);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        kly_set(ecs, cam, KlyTransform, { eye, kly_quat_look_rotation(kly_v3_norm(kly_v3_sub(at, eye)), kly_v3(0, 1, 0)), { 1, 1, 1 } });
        kly_set(ecs, cam, KlyCamera, { v[6], 0.02f, 2000.0f });
        capture(c, rt, name, 960, 960, 2);
        views += used;
        while (*views == ';' || *views == ' ') views++;
    }
    kly_runtime_destroy(rt);
}

/* ---- the editor ---------------------------------------------------------------- */


bool editor_open(Ctx *c, Ed *e, const char *name, uint32_t w, uint32_t h) {
    memset(e, 0, sizeof *e);
    e->w = w, e->h = h;
    e->rhi = kly_editor_rhi_create(0, false);
    if (!e->rhi) {
        fprintf(stderr, "klyto-screenshots: no Vulkan device\n");
        return false;
    }
    snprintf(e->cfg, sizeof e->cfg, "%s/.klyto/screenshots-%s", c->example, name); /* default layout */
    kly_fs_mkdirs(e->cfg);
    e->ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = e->cfg, .rhi = e->rhi });
    if (!kly_editor_open_project(e->ed, c->example)) return false;
    /* the example's script components come from its game module: without
     * waiting for its build, the inspector shows them as unknown */
    if (!kly_editor_modules_wait(e->ed, 600000)) fprintf(stderr, "klyto-screenshots: the example's game module didn't load\n");
    kly_editor_assets_wait(e->ed);
    kly_editor_show_panel(e->ed, "Viewport", true); /* the project keeps the layout of the shot before */
    return true;
}

void editor_frames(Ed *e, int n) {
    for (int i = 0; i < n; ++i) kly_editor_frame(e->ed, 1.0f / 60.0f, e->w, e->h);
}

void editor_capture(Ctx *c, Ed *e, const char *name) {
    editor_frames(e, 4);
    kly_editor_wait_resident(e->ed);
    editor_frames(e, 2);
    kly_editor_wait_resident(e->ed);
    uint8_t *px = kly_alloc((size_t)e->w * e->h * 4);
    if (kly_editor_render_offscreen(e->ed, px)) save(c, name, px, e->w, e->h);
    else c->failed++;
    kly_free(px);
}

void editor_close(Ed *e) {
    if (e->ed) kly_editor_destroy(e->ed);
    if (e->rhi) kly_editor_rhi_destroy(e->rhi);
}

/* Clicks a widget by its label (after a frame drew it). */
bool click(Ed *e, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(e->ed, label, &r)) return false;
    kly_editor_ui_click(e->ed, r.x + r.w * 0.5f, r.y + r.h * 0.5f, false);
    editor_frames(e, 3);
    return true;
}

void cam(Ed *e, KlyVec3 pos, float yaw, float pitch) {
    e->ed->vp.cam.pos = pos;
    e->ed->vp.cam.yaw = yaw;
    e->ed->vp.cam.pitch = pitch;
}


/* The editor in the Entrance Hall: viewport, outliner, inspector, the
 * tilemap Build panel and the Zone Map. */
static void shot_editor(Ctx *c) {
    Ed e;
    if (!editor_open(c, &e, "editor", 1600, 900)) { c->failed++; editor_close(&e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    KlyEntity g = kly_entity_by_guid(kly_editor_ecs(e.ed), GREETER_GUID);
    if (g) kly_editor_select(e.ed, g);
    kly_editor_show_panel(e.ed, "Inspector", true);
    kly_editor_show_panel(e.ed, "Build", true);
    cam(&e, kly_v3(12.0f, 2.0f, 26.0f), 0.3f, -0.08f);
    editor_capture(c, &e, "editor");
    editor_close(&e);
}

/* The portal glow shader graph: node previews and the material preview. */
static void shot_shader_graph(Ctx *c) {
    Ed e;
    if (!editor_open(c, &e, "shader-graph", 1600, 900)) { c->failed++; editor_close(&e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    if (!kly_editor_shader_graph_open(e.ed, "materials/portal_glow.kgraph")) c->failed++;
    kly_editor_show_panel(e.ed, "Shader Graph", true);
    kly_editor_show_panel(e.ed, "Graph", true);
    kly_editor_show_panel(e.ed, "Viewport", false); /* the Graph tab shares its dock */
    editor_frames(&e, 4);
    if (getenv("KLY_SLANGC")) kly_editor_shader_graph_compile(e.ed);
    kly_editor_shader_graph_wait(e.ed);
    kly_editor_shader_graph_previews_wait(e.ed);
    editor_frames(&e, 6);
    kly_editor_shader_graph_previews_wait(e.ed);
    editor_capture(c, &e, "shader-graph");
    editor_close(&e);
}


/* The intro cutscene's timeline, with its cameras in the viewport. */
static void shot_timeline(Ctx *c) {
    Ed e;
    if (!editor_open(c, &e, "timeline", 1600, 900)) { c->failed++; editor_close(&e); return; }
    kly_editor_set_active_zone(e.ed, "Main", kly_iv3(0, 0, 0));
    editor_frames(&e, 2);
    KlyEntity d = kly_entity_by_guid(kly_editor_ecs(e.ed), INTRO_DIRECTOR);
    if (d) kly_editor_select(e.ed, d);
    kly_editor_show_panel(e.ed, "Timeline", true);
    editor_frames(&e, 4);
    kly_editor_anim_set_time(e.ed, 1.6f);
    click(&e, "tl.preview_cameras"); /* the viewport looks through the shot's camera */
    editor_capture(c, &e, "timeline");
    editor_close(&e);
}

int main(int argc, char **argv) {
    Ctx c = { 0 };
    const char *example = "examples/jac";
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--slangc=", 9) == 0) {
#if defined(_WIN32)
            _putenv_s("KLY_SLANGC", argv[i] + 9);
#else
            setenv("KLY_SLANGC", argv[i] + 9, 1);
#endif
        } else if (strncmp(argv[i], "--char-base=", 12) == 0) {
            /* the character base the build generated (zig build charbase) */
#if defined(_WIN32)
            _putenv_s("KLY_CHAR_BASE_DIR", argv[i] + 12);
#else
            setenv("KLY_CHAR_BASE_DIR", argv[i] + 12, 1);
#endif
        } else if (strcmp(argv[i], "--example") == 0 && i + 1 < argc) {
            example = argv[++i];
        } else if (strcmp(argv[i], "--look") == 0 && i + 1 < argc) {
            c.look = argv[++i];
        } else if (strcmp(argv[i], "--set") == 0 && i + 1 < argc) {
            c.set = argv[++i];
        } else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
            c.only = argv[++i];
        } else if (!c.out && argv[i][0] != '-') {
            c.out = argv[i];
        } else {
            c.out = NULL;
            break;
        }
    }
    if (!c.out) {
        fprintf(stderr, "usage: klyto-screenshots OUT_DIR [--set readme|docs] [--example DIR] [--only NAME] [--slangc=PATH] [--look VIEW]\n");
        return 2;
    }
    /* The example's furnished rooms use the art packs, which git doesn't
     * hold: without them the shots render empty rooms without a word. */
    char art[1024];
    snprintf(art, sizeof art, "%s/assets/thirdparty/kaykit_furniture", example);
    if (!kly_fs_exists(art)) {
        fprintf(stderr, "klyto-screenshots: %s is missing; the example's furniture and props would be left out.\n"
                        "Fetch the art packs first: zig build example-assets -Dfetch-art\n", art);
        return 1;
    }
    kly_fs_mkdirs(c.out);
    /* game modules (runtime_with .build_modules) build against this checkout's headers */
    char inc[1200];
    if (!getenv("KLY_INCLUDE_DIR") && kly_fs_exists("include/kly")) {
#if defined(_WIN32)
        if (_fullpath(inc, "include", sizeof inc)) _putenv_s("KLY_INCLUDE_DIR", inc);
#else
        if (realpath("include", inc)) setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
    }
    /* a private copy of the example */
    const char *tmp = getenv("TMPDIR");
#if defined(_WIN32)
    if (!tmp) tmp = getenv("TEMP");
#endif
    snprintf(c.example, sizeof c.example, "%s/klyto-screenshots", tmp && tmp[0] ? tmp : "/tmp");
    kly_fs_remove_tree(c.example);
    copy_tree(example, c.example);
    if (!kly_fs_exists(c.example)) {
        fprintf(stderr, "klyto-screenshots: cannot copy %s\n", example);
        return 1;
    }
    static const struct { const char *name; void (*fn)(Ctx *); } shots[] = {
        { "meadow", shot_meadow },             { "nature", shot_nature },             { "hall", shot_hall },  { "sky", shot_sky },  { "pond", shot_pond },                { "characters", shot_characters }, { "editor", shot_editor },
        { "shader-graph", shot_shader_graph }, { "timeline", shot_timeline },
    };
    bool docs = c.set && strcmp(c.set, "docs") == 0;
    if (c.set && !docs && strcmp(c.set, "readme") != 0) {
        fprintf(stderr, "klyto-screenshots: unknown set %s (readme, docs)\n", c.set);
        return 2;
    }
    if (c.look) shot_look(&c);
    for (size_t i = 0; i < sizeof shots / sizeof shots[0] && !c.look && !docs; ++i)
        if (wanted(&c, shots[i].name)) shots[i].fn(&c);
    /* the manual's shots (docs/manual/images), one table per section */
    const Shot *sets[] = { docs_start_shots, docs_walkthrough_shots, docs_worlds_shots,
                           docs_gameplay_shots, docs_look_shots, docs_ship_shots, docs_hero_shots,
                           docs_editor_shots,
                           docs_tools_shots };
    int ran = 0;
    for (size_t k = 0; k < sizeof sets / sizeof sets[0] && docs && !c.look; ++k)
        for (const Shot *s = sets[k]; s->name; ++s)
            if (wanted(&c, s->name)) { s->fn(&c); ran++; }
    if (docs && c.only && !ran) {
        fprintf(stderr, "klyto-screenshots: no docs shot named %s\n", c.only);
        c.failed++;
    }
    kly_fs_remove_tree(c.example);
    return c.failed ? 1 : 0;
}
