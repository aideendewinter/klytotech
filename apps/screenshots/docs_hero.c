/* klyto-screenshots --set docs: the homepage's hero sequence, a camera pass
 * through the Meadow's portal into the Entrance Hall, as numbered frames
 * (OUT/hero/frame-0001.png ...) that tools/encode-hero.sh turns into video.
 * Rendered only when named (--only hero): it is long.
 *
 * The camera is an entity with KlyPortalTraveller that view 0 follows, moved
 * every tick along a fixed path: the portal system carries it into the Main
 * world when it crosses the portal's face, as it would a player, and
 * streaming follows it there. Fixed path, ticks and waits: a rerun gives the
 * same frames (up to texture streaming).
 *
 * KLY_HERO_FRAMES (default 360: 12 s at 30 fps) and KLY_HERO_SIZE ("WxH",
 * default 1280x720) change the length and size, e.g. for a quick preview. */
#include "shots.h"

#include "kly/fs.h"
#include "kly/mem.h"
#include "kly/portal.h"
#include "kly/render.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

#define HERO_FPS 30
#define TICKS_PER_FRAME 2 /* 60 Hz ticks */

/* The path in the Meadow's zone-local metres (Outdoors, cell 0). The portal
 * stands at (32, 0, 40) facing +Z; past its face (z < 40) the same path
 * continues on the far side, in the Entrance Hall. */
static const KlyVec3 path[] = {
    { 26.5f, 2.4f, 51.5f }, { 29.3f, 1.9f, 46.5f }, { 31.6f, 1.65f, 43.0f },
    { 32.0f, 1.6f, 39.4f }, { 32.1f, 1.6f, 38.2f }, { 32.15f, 1.6f, 37.7f },
};
#define PATH_N ((int)(sizeof path / sizeof path[0]))

static float catmull1(float a, float b, float c, float d, float t) {
    float t2 = t * t, t3 = t2 * t;
    return 0.5f * (2 * b + (-a + c) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (-a + 3 * b - 3 * c + d) * t3);
}

/* The point at u in [0, 1] along the path (eased a little; never stops). */
static KlyVec3 at(float u) {
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    u = u * u * (3 - 2 * u) * 0.35f + u * 0.65f;
    float s = u * (PATH_N - 1);
    int i = (int)s;
    if (i >= PATH_N - 1) i = PATH_N - 2;
    float t = s - (float)i;
    KlyVec3 a = path[i > 0 ? i - 1 : 0], b = path[i], c = path[i + 1], d = path[i + 2 < PATH_N ? i + 2 : PATH_N - 1];
    return kly_v3(catmull1(a.x, b.x, c.x, d.x, t), catmull1(a.y, b.y, c.y, d.y, t), catmull1(a.z, b.z, c.z, d.z, t));
}

/* The camera at u (Meadow coordinates): along the path, looking a little
 * ahead and down; once through, it slows and turns left across the room
 * (bookcases, the reading nook) rather than walking into the far wall. */
static void pose(float u, KlyVec3 *pos, KlyQuat *rot) {
    *pos = at(u);
    KlyVec3 dir = u < 0.92f ? kly_v3_sub(at(u + 0.08f), *pos) : kly_v3_sub(at(1.0f), at(0.92f));
    float drift = u > 0.62f ? (u - 0.62f) / 0.38f : 0.0f;
    drift = drift * drift * (3 - 2 * drift);
    dir = kly_v3_norm(kly_v3_add(kly_v3_norm(dir), kly_v3(0.9f * drift, -0.05f, 0)));
    *rot = kly_quat_look_rotation(dir, kly_v3(0, 1, 0));
}

/* Meadow coordinates past the portal, as the link maps them into the hall:
 * the hall's portal (10, 0.2, 20) is the Meadow's turned 180 degrees about +Y. */
static void to_hall(KlyVec3 *pos, KlyQuat *rot) {
    *pos = kly_v3(10.0f - (pos->x - 32.0f), pos->y + 0.2f, 20.0f - (pos->z - 40.0f));
    *rot = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), 3.14159265f), *rot);
}

static void move_cam(KlyEcs *ecs, KlyEntity e, float u) {
    KlyVec3 pos;
    KlyQuat rot;
    pose(u, &pos, &rot);
    const KlyPortalTraveller *tr = kly_get(ecs, e, KlyPortalTraveller);
    if (tr && tr->crossings > 0) to_hall(&pos, &rot);
    kly_set(ecs, e, KlyTransform, { pos, rot, { 1, 1, 1 } });
}

static void hero(Ctx *c) {
    if (!c->only) return; /* only when asked for: --only hero */
    int frames = getenv("KLY_HERO_FRAMES") ? atoi(getenv("KLY_HERO_FRAMES")) : 12 * HERO_FPS;
    uint32_t w = 1280, h = 720;
    if (getenv("KLY_HERO_SIZE")) sscanf(getenv("KLY_HERO_SIZE"), "%ux%u", &w, &h);
    if (frames < 2) frames = 2;
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/hero", c->out);
    kly_fs_mkdirs(dir);

    KlyRuntime *rt = runtime(c);
    if (!rt) { c->failed++; return; }
    start(rt, "Outdoors", kly_v3(40, 0.2f, 60)); /* the (bodiless) player, out of shot */
    KlyVec3 p0;
    KlyQuat r0;
    pose(0, &p0, &r0);
    KlyEntity cam_e = look(rt, "Outdoors", kly_iv3(0, 0, 0), "hero_cam", p0, kly_v3_add(p0, kly_quat_rotate(r0, kly_v3(0, 0, -1))), 62.0f);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    kly_ensure(ecs, cam_e, KlyPortalTraveller);
    move_cam(ecs, cam_e, 0);

    /* frame 1 settles as capture() does a still: streaming, shaders, HLOD
     * bakes and textures all in first */
    uint8_t *px = kly_alloc((size_t)w * h * 4);
    kly_runtime_settle(rt, 0);
    kly_runtime_wait_shaders(rt);
    bool ok = true;
    for (int f = 0; f < 12 && ok; ++f) {
        kly_runtime_run_ticks(rt, 20);
        move_cam(ecs, cam_e, 0);
        kly_runtime_wait_resident(rt);
        ok = kly_runtime_render_offscreen(rt, w, h, px);
    }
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
    kly_portal_traveller_reset(ecs, cam_e);

    /* the pass: the camera moved before each tick; every frame waits for
     * what streaming wants (the hall comes to Full as the portal nears) */
    int ticks = frames * TICKS_PER_FRAME;
    for (int f = 0; f < frames && ok; ++f) {
        for (int k = 1; k <= TICKS_PER_FRAME; ++k) {
            move_cam(ecs, cam_e, (float)(f * TICKS_PER_FRAME + k) / (float)ticks);
            kly_runtime_run_ticks(rt, 1);
        }
        move_cam(ecs, cam_e, (float)((f + 1) * TICKS_PER_FRAME) / (float)ticks); /* the hall pose after a crossing */
        kly_runtime_settle(rt, 0);
        kly_runtime_wait_resident(rt);
        ok = kly_runtime_render_offscreen(rt, w, h, px);
        if (!ok) break;
        char name[64];
        snprintf(name, sizeof name, "hero/frame-%04d", f + 1);
        save(c, name, px, w, h);
    }
    const KlyPortalTraveller *tr = kly_get(ecs, cam_e, KlyPortalTraveller);
    if (!tr || tr->crossings != 1) {
        fprintf(stderr, "klyto-screenshots: the hero camera crossed the portal %u times (expected 1)\n", tr ? tr->crossings : 0u);
        c->failed++;
    }
    if (!ok) c->failed++;
    kly_free(px);
    kly_runtime_destroy(rt);
}

const Shot docs_hero_shots[] = {
    { "hero", hero },
    { NULL, NULL },
};
