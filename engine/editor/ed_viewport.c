/* Klytotech editor — the viewport.
 *
 * Renders the resident zones (through the renderer, ed_scene_gpu.c: real
 * meshes from cooked assets, proxy boxes for entities without one, the
 * selection outlined) and draws everything that makes the active zone
 * obvious on top:
 *
 *  - the active zone's core as a solid accent-coloured box and its
 *    placement limit as a dashed box;
 *  - Full neighbours tinted faintly, LOD zones desaturated (their content is
 *    not loaded: they show as footprints), both with thin outlines; the
 *    tint and desaturation are a pass over the rendered image
 *    (ed_scene_gpu.c), so real meshes and terrain show them too;
 *  - entities of other zones visible but locked: clicking one offers "Make
 *    this zone active";
 *  - gizmos (move / rotate / scale) on the selection; drags snap (grid with
 *    per-world unit and per-tool override, rotation increments, object
 *    snapping, surface alignment) and are clamped to the placement limit;
 *    a blocked drag shows the limit face in red with an explanatory tooltip.
 *
 * All positions are in the active zone's local space; other zones are
 * offset by the exact difference of their origins. The camera never picks
 * the active zone: only explicit choices do. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_types.h"
#include "kly/ecs.h"
#include "kly/editor_tools.h"
#include "kly/editor_undo.h"
#include "kly/log.h"
#include "kly/portal.h"
#include "kly/runtime.h"
#include "kly/sound.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

void ed_viewport_init(KlyEditor *ed) {
    EdViewport *vp = &ed->vp;
    kly_vec_free(&vp->pick);
    memset(vp, 0, sizeof *vp);
    vp->cam.fov_y = 60.0f * KLY_DEG2RAD;
    vp->cam.speed = 20.0f;
    vp->cam.yaw = 0.0f;
    vp->cam.pitch = -0.42f;
    vp->gizmo = ED_GIZMO_MOVE;
    vp->snap = (EdSnapSettings){ .grid = true, .grid_unit = 1.0f, .rotate = true, .rotate_deg = 15.0f,
                                 .scale = false, .scale_step = 0.1f };
    vp->drag_axis = -1;
    vp->show_grid = true;
    vp->show_lights = true;
}

static KlyVec3 cam_forward(const EdCamera *c) {
    return kly_v3(-sinf(c->yaw) * cosf(c->pitch), sinf(c->pitch), -cosf(c->yaw) * cosf(c->pitch));
}

KlyMat4 ed_viewport_view(const KlyEditor *ed) {
    const EdCamera *c = &ed->vp.cam;
    return kly_mat4_look_at(c->pos, kly_v3_add(c->pos, cam_forward(c)), kly_v3(0, 1, 0));
}

KlyMat4 ed_viewport_proj(const KlyEditor *ed) {
    float aspect = ed->vp.h > 0 ? ed->vp.w / ed->vp.h : 1.0f;
    return kly_mat4_perspective(ed->vp.cam.fov_y, aspect, 0.1f, 4000.0f);
}

KlyVec3 ed_zone_offset(const KlyEditor *ed, KlyIVec3 anchor) {
    if (!ed->zones.world) return kly_v3(0, 0, 0);
    return kly_world_camera_offset(ed->zones.world, anchor, ed->zones.anchor);
}

static KlyVec4 clip_of(const KlyEditor *ed, KlyVec3 p) {
    KlyMat4 vpm = kly_mat4_mul(ed_viewport_proj(ed), ed_viewport_view(ed));
    return kly_mat4_mul_v4(vpm, kly_v4(p.x, p.y, p.z, 1));
}

static ImVec2 clip_to_screen(const KlyEditor *ed, KlyVec4 c) {
    float x = c.x / c.w, y = c.y / c.w;
    return ed_v2(ed->vp.x + (x * 0.5f + 0.5f) * ed->vp.w, ed->vp.y + (y * 0.5f + 0.5f) * ed->vp.h);
}

bool ed_viewport_project(const KlyEditor *ed, KlyVec3 p, float *sx, float *sy) {
    KlyVec4 c = clip_of(ed, p);
    if (c.w <= 1e-4f) return false;
    ImVec2 s = clip_to_screen(ed, c);
    *sx = s.x;
    *sy = s.y;
    return true;
}

void ed_viewport_ray(const KlyEditor *ed, float sx, float sy, KlyVec3 *origin, KlyVec3 *dir) {
    float nx = ((sx - ed->vp.x) / KLY_MAX(ed->vp.w, 1.0f)) * 2.0f - 1.0f;
    float ny = ((sy - ed->vp.y) / KLY_MAX(ed->vp.h, 1.0f)) * 2.0f - 1.0f;
    KlyMat4 inv = kly_mat4_inverse(kly_mat4_mul(ed_viewport_proj(ed), ed_viewport_view(ed)));
    KlyVec4 a = kly_mat4_mul_v4(inv, kly_v4(nx, ny, 0.0f, 1));
    KlyVec4 b = kly_mat4_mul_v4(inv, kly_v4(nx, ny, 1.0f, 1));
    KlyVec3 pa = kly_v3(a.x / a.w, a.y / a.w, a.z / a.w), pb = kly_v3(b.x / b.w, b.y / b.w, b.z / b.w);
    *origin = ed->vp.cam.pos;
    *dir = kly_v3_norm(kly_v3_sub(pb, pa));
}

/* ---- drawing helpers ---- */

/* Clips a 3D segment to the space in front of the camera, then draws it
 * (solid, or dashed in screen space). */
static void line3(KlyEditor *ed, ImDrawList *dl, KlyVec3 a, KlyVec3 b, ImU32 col, float thick, float dash) {
    KlyVec4 ca = clip_of(ed, a), cb = clip_of(ed, b);
    const float nearw = 0.1f;
    if (ca.w < nearw && cb.w < nearw) return;
    if (ca.w < nearw || cb.w < nearw) {
        float t = (nearw - ca.w) / (cb.w - ca.w);
        KlyVec4 m = kly_v4(ca.x + (cb.x - ca.x) * t, ca.y + (cb.y - ca.y) * t, ca.z + (cb.z - ca.z) * t, nearw);
        if (ca.w < nearw) ca = m;
        else cb = m;
    }
    ImVec2 sa = clip_to_screen(ed, ca), sb = clip_to_screen(ed, cb);
    if (dash <= 0) {
        ImDrawList_AddLine(dl, sa, sb, col, thick);
        return;
    }
    float dx = sb.x - sa.x, dy = sb.y - sa.y, len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f || len > 1e5f) return;
    float ux = dx / len, uy = dy / len;
    for (float s = 0; s < len; s += dash * 2) {
        float e = KLY_MIN(s + dash, len);
        ImDrawList_AddLine(dl, ed_v2(sa.x + ux * s, sa.y + uy * s), ed_v2(sa.x + ux * e, sa.y + uy * e), col, thick);
    }
}

void ed_viewport_line(KlyEditor *ed, void *draw_list, KlyVec3 a, KlyVec3 b, uint32_t col, float thick) {
    line3(ed, draw_list, a, b, col, thick, 0);
}

static void box3(KlyEditor *ed, ImDrawList *dl, KlyAabb b, ImU32 col, float thick, float dash) {
    KlyVec3 c[8];
    for (int i = 0; i < 8; i++)
        c[i] = kly_v3((i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z);
    static const int e[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                  { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    for (int i = 0; i < 12; i++) line3(ed, dl, c[e[i][0]], c[e[i][1]], col, thick, dash);
}

static KlyAabb aabb_offset(KlyAabb b, KlyVec3 o) { return (KlyAabb){ kly_v3_add(b.min, o), kly_v3_add(b.max, o) }; }

/* Filled quad of one face of a box (blocked placement limit face). */
static void face3(KlyEditor *ed, ImDrawList *dl, KlyAabb b, uint32_t face, ImU32 fill, ImU32 edge) {
    int axis = (int)face / 2;
    bool pos = face & 1;
    KlyVec3 q[4];
    for (int i = 0; i < 4; i++) {
        float u = (i == 1 || i == 2) ? 1.0f : 0.0f, v = (i >= 2) ? 1.0f : 0.0f;
        float *mn = &b.min.x, *mx = &b.max.x;
        float p[3];
        int a1 = (axis + 1) % 3, a2 = (axis + 2) % 3;
        p[axis] = pos ? mx[axis] : mn[axis];
        p[a1] = mn[a1] + (mx[a1] - mn[a1]) * u;
        p[a2] = mn[a2] + (mx[a2] - mn[a2]) * v;
        q[i] = kly_v3(p[0], p[1], p[2]);
    }
    ImVec2 s[4];
    for (int i = 0; i < 4; i++) {
        float x, y;
        if (!ed_viewport_project(ed, q[i], &x, &y)) return;
        s[i] = ed_v2(x, y);
    }
    ImDrawList_AddQuadFilled(dl, s[0], s[1], s[2], s[3], fill);
    for (int i = 0; i < 4; i++) line3(ed, dl, q[i], q[(i + 1) % 4], edge, 3.0f, 0);
}

/* ---- scene extraction ---- */

static uint32_t mix_rgba(uint32_t a, uint32_t b, float t) {
    uint32_t r = 0;
    for (int s = 24; s >= 0; s -= 8) {
        float x = (float)((a >> s) & 0xff), y = (float)((b >> s) & 0xff);
        r |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return r;
}

static uint32_t entity_color(KlyEditor *ed, KlyEntity e) {
    const KlyEditorProxy *p = kly_get(ed->ecs, e, KlyEditorProxy);
    if (p && (p->color.x > 0 || p->color.y > 0 || p->color.z > 0)) {
        ImVec4 v = ed_v4(p->color.x, p->color.y, p->color.z, 1);
        return ed_v4_rgba(v);
    }
    static const uint32_t palette[] = { 0x8fa3bfff, 0xb39b7dff, 0x8fb39bff, 0xa98fbfff, 0xbfae8fff, 0x8fb7bfff };
    uint64_t g = kly_entity_guid(ed->ecs, e);
    return palette[kly_hash_u64(g) % KLY_ARRAY_COUNT(palette)];
}

/* The entity's box in its zone: its mesh's bounds when the mesh is cooked,
 * else the unit proxy box. */
KlyAabb ed_entity_box(KlyEditor *ed, KlyEntity e, const KlyTransform *t) {
    KlyAabb box = { kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0.5f, 0.5f, 0.5f) };
    const KlyStaticMesh *sm = kly_get(ed->ecs, e, KlyStaticMesh);
    KlyAabb mb;
    if (sm && sm->asset && ed_mesh_bounds(ed, sm->asset, sm->mesh, &mb)) box = mb;
    return kly_aabb_transform(box, kly_transform_matrix(*t));
}

typedef EdPickable Pickable;
#define g_pick (ed->vp.pick)

static int light_guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const EdSceneLight *)a)->guid, y = ((const EdSceneLight *)b)->guid;
    return x < y ? -1 : x > y;
}

static int probe_guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const EdSceneProbe *)a)->guid, y = ((const EdSceneProbe *)b)->guid;
    return x < y ? -1 : x > y;
}

/* An entity's part in the viewport's lighting, like in the game: its
 * KlyLight (when the viewport's lights are on) and its KlyEnvironment. */
static void scene_light_env(KlyEditor *ed, KlyEntity e, KlyMat4 full, KlyVec3 offset, const KlyEnvironment **env_win,
                            uint64_t *env_guid) {
    const KlyEnvironment *ev = kly_get(ed->ecs, e, KlyEnvironment);
    if (ev) {
        uint64_t id = kly_entity_guid(ed->ecs, e);
        if (!*env_win || ev->priority > (*env_win)->priority || (ev->priority == (*env_win)->priority && id < *env_guid)) {
            *env_win = ev;
            *env_guid = id;
        }
    }
    const KlyLightProbe *lp = ed->vp.show_lights ? kly_get(ed->ecs, e, KlyLightProbe) : NULL;
    if (lp) {
        KlyVec3 c = kly_v3_add(offset, kly_v3(full.m[12], full.m[13], full.m[14]));
        KlyProbeDesc d = { .id = kly_entity_guid(ed->ecs, e), .kind = lp->type ? KLY_PROBE_REFLECTION : KLY_PROBE_GRID,
                           .center = c, .half_extents = kly_v3_scale(lp->size, 0.5f), .spacing = lp->spacing };
        float key[7] = { c.x, c.y, c.z, lp->size.x, lp->size.y, lp->size.z, lp->spacing };
        d.revision = (uint32_t)kly_hash_bytes(key, sizeof key, lp->type);
        kly_vec_push(&ed->scene.probes, ((EdSceneProbe){ d.id, d }));
    }
    const KlyLight *l = ed->vp.show_lights ? kly_get(ed->ecs, e, KlyLight) : NULL;
    KlyRenderLight rl;
    const KlyTransform *t = l ? kly_get(ed->ecs, e, KlyTransform) : NULL;
    if (!l || !kly_light_render(l, t ? t->rot : kly_quat_identity(), &rl)) return;
    /* the parents' rotation too: the direction in the zone */
    KlyVec3 d = kly_v3(-full.m[8], -full.m[9], -full.m[10]);
    if (kly_v3_len2(d) > 0) rl.direction = kly_v3_norm(d);
    rl.position = kly_v3_add(offset, kly_v3(full.m[12], full.m[13], full.m[14]));
    kly_vec_push(&ed->scene.lights, ((EdSceneLight){ kly_entity_guid(ed->ecs, e), rl }));
}

/* A KlyWater volume: its surface for the viewport's water, relative to
 * the active zone for now (made camera-relative once the camera is known). */
static void scene_water(KlyEditor *ed, KlyEntity e, KlyMat4 full, KlyVec3 offset) {
    const KlyWater *wv = kly_get(ed->ecs, e, KlyWater);
    if (!wv) return;
    KlyVec3 sx = kly_v3(full.m[0], full.m[1], full.m[2]), sy = kly_v3(full.m[4], full.m[5], full.m[6]),
            sz = kly_v3(full.m[8], full.m[9], full.m[10]);
    float lx = kly_v3_len(sx), ly = kly_v3_len(sy), lz = kly_v3_len(sz);
    KlyVec3 h = kly_v3(fabsf(wv->half_extents.x) * lx, fabsf(wv->half_extents.y) * ly, fabsf(wv->half_extents.z) * lz);
    if (!(h.x > 0 && h.y > 0 && h.z > 0)) return;
    float l = sqrtf(sx.x * sx.x + sx.z * sx.z);
    KlyWaterBodyView b = { .center = kly_v3_add(offset, kly_v3(full.m[12], full.m[13] + h.y, full.m[14])),
                           .half_x = h.x, .half_z = h.z, .yaw = l > 1e-6f ? atan2f(sx.z / l, sx.x / l) : 0.0f,
                           .depth = 2.0f * h.y };
    kly_water_volume_look(wv, &b.look);
    kly_vec_push(&ed->scene.water_bodies, b);
}

/* Zones of other worlds the active world's portals open onto (loaded
 * read-only, ed_portal_foreign_zones): their meshes and boxes, drawn only
 * in the views through those portals. Not pickable, not lit by their own
 * lights (the portal views are lit like the viewport). */
static void extract_foreign(KlyEditor *ed, EdScene *s) {
    KlyWorld *w = ed->zones.world;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        KlyWorld *rw = NULL;
        if (!r->foreign || !r->loaded || !kly_project_zone_resolve(ed->project, r->key, &rw) || !rw || rw == w) continue;
        EdSceneZone z = { .key = r->key, .revision = r->revision, .tier = KLY_EDITOR_TIER_FULL, .world = rw,
                          .base = r->anchor, .offset = kly_v3(0, 0, 0), .first_box = s->boxes.len,
                          .first_mesh = s->meshes.len, .core = kly_world_zone_bounds(rw, r->key, KLY_REGION_CORE) };
        KlyEntity zent = kly_world_zone_entity(rw, r->key);
        KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ },
                                                                        { kly_pair(KLY_ID(InZone), zent), KLY_ACCESS_NONE } } });
        for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
            const KlyTransform *t = kly_field(&it, KlyTransform, 0);
            for (uint32_t i = 0; i < it.count; i++) {
                KlyEntity e = it.entities[i];
                const KlyEditorProxy *px = kly_get(ed->ecs, e, KlyEditorProxy);
                if (px && px->hidden) continue;
                KlyMat4 m = kly_transform_matrix(t[i]), full = m;
                KlyEntity parent = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
                for (int d = 0; parent && d < 16; d++) {
                    const KlyTransform *pt = kly_get(ed->ecs, parent, KlyTransform);
                    if (pt) {
                        full = kly_mat4_mul(kly_transform_matrix(*pt), full);
                        KlyTransform pr = *pt;
                        pr.scale = kly_v3(1, 1, 1);
                        m = kly_mat4_mul(kly_transform_matrix(pr), m);
                    }
                    parent = kly_target(ed->ecs, parent, KLY_ID(ChildOf), 0);
                }
                uint32_t c = entity_color(ed, e);
                const KlyStaticMesh *sm = kly_get(ed->ecs, e, KlyStaticMesh);
                if (sm && sm->asset)
                    kly_vec_push(&s->meshes, ((EdSceneMesh){ .model = sm->asset, .mesh = sm->mesh, .transform = full, .proxy = m,
                                                             .proxy_color = c, .zone = s->zones.len, .material = sm->material }));
                else if (!kly_has(ed->ecs, e, KlySkinnedMesh) && !kly_has(ed->ecs, e, KlyPortal))
                    kly_vec_push(&s->boxes, ((EdSceneBox){ .model = m, .color = c, .zone = s->zones.len }));
            }
        }
        kly_query_free(ed->ecs, q);
        z.box_count = s->boxes.len - z.first_box;
        z.mesh_count = s->meshes.len - z.first_mesh;
        kly_vec_push(&s->zones, z);
    }
}

static void extract(KlyEditor *ed) {
    EdScene *s = &ed->scene;
    kly_vec_clear(&s->zones);
    kly_vec_clear(&s->boxes);
    kly_vec_clear(&g_pick);
    ed->vp.sound_radius[0] = ed->vp.sound_radius[1] = 0;
    kly_vec_clear(&s->meshes);
    kly_vec_clear(&s->skins);
    kly_vec_clear(&s->skin_matrices);
    kly_vec_clear(&s->skin_weights);
    kly_vec_clear(&s->lights);
    kly_vec_clear(&s->probes);
    s->bake_probes = ed->vp.bake_probes > 0;
    if (ed->vp.bake_probes) ed->vp.bake_probes--;
    kly_vec_clear(&s->water_bodies);
    memset(&s->water, 0, sizeof s->water);
    s->has_wind = false;
    s->env_set = false;
    s->view = ed_viewport_view(ed);
    s->proj = ed_viewport_proj(ed);
    s->cam_pos = ed->vp.cam.pos;
    s->cam_rot = kly_quat_look_rotation(cam_forward(&ed->vp.cam), kly_v3(0, 1, 0));
    s->near_m = 0.1f;
    s->world = NULL;
    kly_vec_clear(&s->portals);
    s->clear = th(ed)->colors[ED_COL_VIEWPORT_BG];
    s->accent = th(ed)->colors[ED_COL_ACCENT];
    s->tint_full = th(ed)->colors[ED_COL_TIER_FULL];
    kly_environment_read(NULL, &s->environment);
    s->sky = ed->vp.show_sky;
    EdSceneGpu *sg = ed_gpu_scene(ed->gpu);
    KlyWorld *w = ed->zones.world;
    if (!w || !ed->ecs) return;
    ed_char_scene_begin(ed);
    uint32_t accent = th(ed)->colors[ED_COL_ACCENT];
    const KlyEnvironment *env_win = NULL; /* highest priority, then lowest GUID (the game's rule) */
    uint64_t env_guid = 0;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        KlyWorld *rw = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &rw) || rw != w) continue;
        if (r->tier == KLY_EDITOR_TIER_NONE && !r->loaded) continue;
        EdSceneZone z = { .key = r->key, .revision = r->revision, .tier = r->tier,
                          .offset = ed_zone_offset(ed, r->anchor), .first_box = s->boxes.len,
                          .first_mesh = s->meshes.len, .core = kly_world_zone_bounds(w, r->key, KLY_REGION_CORE) };
        if (r->loaded) {
            KlyEntity zent = kly_world_zone_entity(w, r->key);
            KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ },
                                                                            { kly_pair(KLY_ID(InZone), zent), KLY_ACCESS_NONE } } });
            for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
                const KlyTransform *t = kly_field(&it, KlyTransform, 0);
                for (uint32_t i = 0; i < it.count; i++) {
                    KlyEntity e = it.entities[i];
                    const KlyEditorProxy *px = kly_get(ed->ecs, e, KlyEditorProxy);
                    if (px && px->hidden) continue;
                    /* Children are placed relative to their parent: meshes
                     * with the full parent transform, proxy boxes without
                     * inheriting the parent's box size. */
                    /* the animation preview's transform (never written to the ECS) */
                    KlyTransform own = t[i];
                    ed_anim_preview_transform(ed, e, &own);
                    KlyMat4 m = kly_transform_matrix(own), full = m;
                    KlyEntity parent = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
                    for (int d = 0; parent && d < 16; d++) {
                        const KlyTransform *pt = kly_get(ed->ecs, parent, KlyTransform);
                        if (pt) {
                            full = kly_mat4_mul(kly_transform_matrix(*pt), full);
                            KlyTransform pr = *pt;
                            pr.scale = kly_v3(1, 1, 1); /* proxies: don't inherit the box size */
                            m = kly_mat4_mul(kly_transform_matrix(pr), m);
                        }
                        parent = kly_target(ed->ecs, parent, KLY_ID(ChildOf), 0);
                    }
                    scene_light_env(ed, e, full, z.offset, &env_win, &env_guid);
                    scene_water(ed, e, full, z.offset);
                    /* tier tint and desaturation come from the GPU pass */
                    uint32_t c = entity_color(ed, e);
                    bool selected = e == ed->selected;
                    if (selected) c = mix_rgba(c, accent, 0.55f);
                    const KlySoundEmitter *se = selected ? kly_get(ed->ecs, e, KlySoundEmitter) : NULL;
                    if (se && se->spatial) {
                        /* its spheres (overlays): where the game hears it */
                        ed->vp.sound_pos = kly_v3_add(z.offset, kly_v3(full.m[12], full.m[13], full.m[14]));
                        float lo = se->min_distance > 0 ? se->min_distance : 1.0f;
                        float hi = se->max_distance > 0 ? se->max_distance : 100.0f;
                        ed->vp.sound_radius[0] = lo;
                        ed->vp.sound_radius[1] = KLY_MAX(hi, lo);
                    }
                    KlyMat4 pick = m;
                    const KlyStaticMesh *sm = kly_get(ed->ecs, e, KlyStaticMesh);
                    KlyAabb skb;
                    if (ed_anim_scene_skin(ed, e, full, s->zones.len, selected, &skb) ||
                        (!kly_has(ed->ecs, e, KlySkinnedMesh) && ed_char_scene_skin(ed, e, full, s->zones.len, selected, &skb))) {
                        /* animated: skinned on the GPU with the preview's pose */
                        pick = kly_mat4_mul(full, kly_mat4_trs(kly_aabb_center(skb), kly_quat_identity(),
                                                               kly_v3_max(kly_v3_sub(skb.max, skb.min), kly_v3(0.01f, 0.01f, 0.01f))));
                    } else if (sm && sm->asset) {
                        /* the real mesh (its proxy box if the asset isn't cooked) */
                        kly_vec_push(&s->meshes, ((EdSceneMesh){ .model = sm->asset, .mesh = sm->mesh, .transform = full,
                                                                 .proxy = m, .proxy_color = c, .zone = s->zones.len,
                                                                 .selected = selected, .material = sm->material }));
                        KlyAabb mb;
                        if (ed_scene_gpu_mesh_bounds(sg, sm->asset, sm->mesh, &mb))
                            pick = kly_mat4_mul(full, kly_mat4_trs(kly_aabb_center(mb), kly_quat_identity(),
                                                                   kly_v3_max(kly_v3_sub(mb.max, mb.min), kly_v3(0.01f, 0.01f, 0.01f))));
                    } else if (kly_has(ed->ecs, e, KlyWater)) {
                        /* drawn as water: picked by its box */
                        const KlyWater *wv = kly_get(ed->ecs, e, KlyWater);
                        pick = kly_mat4_mul(full, kly_mat4_trs(kly_v3(0, 0, 0), kly_quat_identity(),
                                                               kly_v3_max(kly_v3_scale(wv->half_extents, 2.0f), kly_v3(0.01f, 0.01f, 0.01f))));
                    } else {
                        kly_vec_push(&s->boxes, ((EdSceneBox){ .model = m, .color = c, .zone = s->zones.len,
                                                              .selected = selected }));
                    }
                    KlyMat4 am = kly_mat4_mul(kly_mat4_translate(z.offset), pick);
                    kly_vec_push(&g_pick, (Pickable){ e, r->key, am });
                }
            }
            kly_query_free(ed->ecs, q);
        } else if (r->tier == KLY_EDITOR_TIER_LOD) {
            /* LOD: no entities, just the (desaturated) footprint slab. */
            KlyAabb b = kly_world_zone_bounds(w, r->key, KLY_REGION_CORE);
            KlyVec3 size = kly_v3_sub(b.max, b.min);
            KlyMat4 m = kly_mat4_trs(kly_v3(b.min.x + size.x * 0.5f, b.min.y + 0.1f, b.min.z + size.z * 0.5f),
                                     kly_quat_identity(), kly_v3(size.x * 0.98f, 0.2f, size.z * 0.98f));
            kly_vec_push(&s->boxes, (EdSceneBox){ .model = m, .color = 0x7d8a70ff, .zone = s->zones.len });
        }
        z.box_count = s->boxes.len - z.first_box;
        z.mesh_count = s->meshes.len - z.first_mesh;
        kly_vec_push(&s->zones, z);
    }
    extract_foreign(ed, s);
    ed_build_scene(ed, s);
    s->terrain = ed_terrain_current(ed);
    kly_environment_read(kly_kdl_child(&kly_world_extras(w)->root, "environment"), &s->environment);
    s->sky = ed->vp.show_sky;
    s->env = s->environment;
    if (env_win) kly_environment_override(&s->env, env_win);
    s->env_set = true;
    s->sky_time = s->env.celestial.start + ed->vp.sky_preview;
    if (s->lights.len > 1) qsort(s->lights.data, s->lights.len, sizeof(EdSceneLight), light_guid_cmp);
    if (s->probes.len > 1) qsort(s->probes.data, s->probes.len, sizeof(EdSceneProbe), probe_guid_cmp);
    s->world = w;
    s->anchor = ed->zones.anchor;
    ed_portal_surfaces(ed, &s->portals);
    KlyDVec3 o = ed_active_origin(ed);
    s->cam_world = kly_dv3(o.x + s->cam_pos.x, o.y + s->cam_pos.y, o.z + s->cam_pos.z);
    /* the water: the ocean at the preview time, the volumes camera-relative */
    ed_water_view(ed, w, s->cam_world, &s->water, &s->has_wind, &s->wind);
    kly_vec_foreach(KlyWaterBodyView, b, &s->water_bodies) b->center = kly_v3_sub(b->center, s->cam_pos);
    s->water.bodies = s->water_bodies.data;
    s->water.body_count = s->water_bodies.len;
}

/* ---- placement ---- */

KlyVec3 ed_place_entity(KlyEditor *ed, KlyEntity e, KlyVec3 want_pos, bool *blocked) {
    KlyTransform *t = kly_get_mut(ed->ecs, e, KlyTransform);
    if (blocked) *blocked = false;
    if (!t || ed->zones.implicit) {
        if (t) t->pos = want_pos;
        return want_pos;
    }
    KlyTransform test = *t;
    test.pos = want_pos;
    KlyAabb box = ed_entity_box(ed, e, &test);
    KlyPlacementResult r = kly_world_zone_place(ed->zones.world, ed->zones.active, box);
    KlyVec3 applied = want_pos;
    if (!r.inside) {
        applied = kly_v3_add(want_pos, kly_v3_sub(r.box.min, box.min));
        ed->vp.blocked_faces = r.blocked;
        ed->vp.blocked_box = kly_world_zone_bounds(ed->zones.world, ed->zones.active, KLY_REGION_LIMIT);
        if (blocked) *blocked = r.blocked != 0;
    } else {
        ed->vp.blocked_faces = 0;
    }
    t->pos = applied;
    return applied;
}

static const char *face_name(uint32_t f) {
    static const char *n[] = { "-X", "+X", "-Y", "+Y", "-Z", "+Z" };
    return f < 6 ? n[f] : "?";
}

static void blocked_text(KlyEditor *ed) {
    char faces[32] = "";
    for (uint32_t f = 0; f < 6; f++) {
        if (!(ed->vp.blocked_faces & (1u << f))) continue;
        size_t n = strlen(faces);
        snprintf(faces + n, sizeof faces - n, "%s%s", n ? ", " : "", face_name(f));
    }
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    snprintf(ed->tooltip, sizeof ed->tooltip,
             "Placement blocked at the %s face of %s's placement limit (core + %.0f m overlap). "
             "Objects are saved in the active zone, so they must stay inside it: make the neighbouring zone "
             "active to place this further.",
             faces, id, (double)kly_world_zone_overlap(ed->zones.world, ed->zones.active, KLY_FACE_POS_X));
}

static void blocked_tooltip(KlyEditor *ed) {
    blocked_text(ed);
    igSetTooltip("%s", ed->tooltip);
}

/* ---- gizmo ---- */

static KlyVec3 axis_dir(int a) { return kly_v3(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f); }

static float gizmo_len(const KlyEditor *ed, KlyVec3 p) {
    return KLY_MAX(kly_v3_dist(ed->vp.cam.pos, p) * 0.15f, 0.5f);
}

/* Returns the axis under the mouse (0..2) or -1. */
static int gizmo_hit(KlyEditor *ed, KlyVec3 p, ImVec2 mouse) {
    float len = gizmo_len(ed, p);
    float sx, sy;
    if (!ed_viewport_project(ed, p, &sx, &sy)) return -1;
    int best = -1;
    float bd = 9.0f;
    for (int a = 0; a < 3; a++) {
        float ex, ey;
        if (!ed_viewport_project(ed, kly_v3_add(p, kly_v3_scale(axis_dir(a), len)), &ex, &ey)) continue;
        float d = kly_point_segment_distance(kly_v2(mouse.x, mouse.y), kly_v2(sx, sy), kly_v2(ex, ey));
        if (d < bd) { bd = d; best = a; }
    }
    return best;
}

static void gizmo_draw(KlyEditor *ed, ImDrawList *dl, KlyVec3 p) {
    float len = gizmo_len(ed, p);
    static const EdColor cols[3] = { ED_COL_AXIS_X, ED_COL_AXIS_Y, ED_COL_AXIS_Z };
    for (int a = 0; a < 3; a++) {
        ImU32 col = tc(ed, cols[a]);
        if (ed->vp.dragging && ed->vp.drag_axis == a) col = tc(ed, ED_COL_ACCENT_HOVER);
        KlyVec3 end = kly_v3_add(p, kly_v3_scale(axis_dir(a), len));
        if (ed->vp.gizmo == ED_GIZMO_ROTATE) {
            /* circle around the axis */
            KlyVec3 u = axis_dir((a + 1) % 3), v = axis_dir((a + 2) % 3);
            for (int i = 0; i < 32; i++) {
                float t0 = (float)i / 32.0f * 2 * KLY_PI, t1 = (float)(i + 1) / 32.0f * 2 * KLY_PI;
                KlyVec3 q0 = kly_v3_add(p, kly_v3_add(kly_v3_scale(u, cosf(t0) * len), kly_v3_scale(v, sinf(t0) * len)));
                KlyVec3 q1 = kly_v3_add(p, kly_v3_add(kly_v3_scale(u, cosf(t1) * len), kly_v3_scale(v, sinf(t1) * len)));
                line3(ed, dl, q0, q1, col, 2.5f, 0);
            }
            continue;
        }
        line3(ed, dl, p, end, col, 3.0f, 0);
        float ex, ey;
        if (ed_viewport_project(ed, end, &ex, &ey)) {
            if (ed->vp.gizmo == ED_GIZMO_SCALE) ImDrawList_AddRectFilled(dl, ed_v2(ex - 5, ey - 5), ed_v2(ex + 5, ey + 5), col, 0, 0);
            else ImDrawList_AddCircleFilled(dl, ed_v2(ex, ey), 6.0f, col, 12);
        }
    }
}

static void drag_begin(KlyEditor *ed, int axis, KlyVec3 ro, KlyVec3 rd) {
    EdViewport *vp = &ed->vp;
    const KlyTransform *t = kly_get(ed->ecs, ed->selected, KlyTransform);
    if (!t) return;
    vp->dragging = true;
    vp->drag_axis = axis;
    vp->drag_before = *t;
    vp->drag_start_pos = t->pos;
    float s = 0;
    kly_ray_axis_closest(ro, rd, t->pos, axis_dir(axis), &s);
    vp->drag_grab = kly_v3_add(t->pos, kly_v3_scale(axis_dir(axis), s));
    kly_undo_capture(ed->undo, ed->selected, KLY_ID(KlyTransform));
}

static void collect_snap_targets(KlyEditor *ed, KlyVec(KlyMat4) *out) {
    kly_vec_foreach(Pickable, p, &g_pick) if (p->e != ed->selected) kly_vec_push(out, p->model);
}

static void drag_update(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, ImVec2 mouse_delta) {
    EdViewport *vp = &ed->vp;
    KlyTransform *t = kly_get_mut(ed->ecs, ed->selected, KlyTransform);
    if (!t) return;
    int a = vp->drag_axis;
    if (vp->gizmo == ED_GIZMO_MOVE) {
        float s = 0;
        if (!kly_ray_axis_closest(ro, rd, vp->drag_start_pos, axis_dir(a), &s)) return;
        KlyVec3 grab_now = kly_v3_add(vp->drag_start_pos, kly_v3_scale(axis_dir(a), s));
        KlyVec3 want = kly_v3_add(vp->drag_start_pos, kly_v3_sub(grab_now, vp->drag_grab));
        if (vp->snap.grid) {
            float unit = kly_snap_unit(vp->snap.grid_unit, vp->snap.tool_unit);
            float *c = &want.x;
            c[a] = kly_snap_value(c[a], unit);
        }
        if (vp->snap.object_mode != KLY_SNAP_OBJECT_NONE) {
            KlyVec(KlyMat4) targets = { 0 };
            collect_snap_targets(ed, (void *)&targets);
            KlySnapHit hit;
            if (kly_snap_object((KlySnapObject)vp->snap.object_mode, want, targets.data, targets.len,
                                kly_snap_unit(vp->snap.grid_unit, vp->snap.tool_unit) * 2.0f, &hit)) {
                want = hit.point;
                if (vp->snap.surface_align && vp->snap.object_mode == KLY_SNAP_OBJECT_FACE)
                    t->rot = kly_snap_align_to_normal(t->rot, hit.normal);
            }
            kly_vec_free(&targets);
        }
        bool blocked = false;
        ed_place_entity(ed, ed->selected, want, &blocked);
    } else if (vp->gizmo == ED_GIZMO_ROTATE) {
        float ang = (mouse_delta.x) * 0.01f;
        vp->rot_acc += ang;
        float applied = vp->snap.rotate ? kly_snap_angle(vp->rot_acc, vp->snap.rotate_deg) : vp->rot_acc;
        if (applied != 0.0f) {
            t->rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(axis_dir(a), applied), t->rot));
            vp->rot_acc -= applied;
        }
    } else {
        float s = 0;
        if (!kly_ray_axis_closest(ro, rd, vp->drag_start_pos, axis_dir(a), &s)) return;
        float grab = kly_v3_dot(kly_v3_sub(vp->drag_grab, vp->drag_start_pos), axis_dir(a));
        float now = s;
        float ratio = fabsf(grab) > 1e-3f ? now / grab : 1.0f;
        float *sc = &t->scale.x;
        const float *b0 = &vp->drag_before.scale.x;
        float v = KLY_MAX(b0[a] * ratio, 0.01f);
        if (vp->snap.scale) v = KLY_MAX(kly_snap_value(v, vp->snap.scale_step), vp->snap.scale_step);
        sc[a] = v;
        ed_place_entity(ed, ed->selected, t->pos, NULL);
    }
}

static void drag_end(KlyEditor *ed) {
    EdViewport *vp = &ed->vp;
    vp->dragging = false;
    vp->drag_scripted = false;
    vp->drag_axis = -1;
    static const char *labels[] = { "Move", "Rotate", "Scale" };
    if (kly_undo_commit(ed->undo, ed->selected, KLY_ID(KlyTransform), labels[vp->gizmo]))
        ed_zones_mark_dirty(ed, ed->zones.active);
    vp->blocked_faces = 0;
}

/* ---- picking ---- */

static KlyEntity pick(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, KlyZoneKey *zone) {
    float best = FLT_MAX;
    KlyEntity hit = 0;
    kly_vec_foreach(Pickable, p, &g_pick) {
        float t;
        if (kly_ray_box(ro, rd, p->model, &t) && t < best) {
            best = t;
            hit = p->e;
            *zone = p->zone;
        }
    }
    return hit;
}

/* ---- camera ---- */

static void camera_input(KlyEditor *ed, float dt) {
    ImGuiIO *io = igGetIO_Nil();
    EdCamera *c = &ed->vp.cam;
    if (igIsMouseDown_Nil(ImGuiMouseButton_Right)) {
        c->yaw -= io->MouseDelta.x * 0.005f;
        c->pitch = KLY_CLAMP(c->pitch - io->MouseDelta.y * 0.005f, -1.5f, 1.5f);
        KlyVec3 f = cam_forward(c), r = kly_v3_norm(kly_v3_cross(f, kly_v3(0, 1, 0)));
        float sp = c->speed * dt * (igIsKeyDown_Nil(ImGuiKey_LeftShift) ? 4.0f : 1.0f);
        if (igIsKeyDown_Nil(ImGuiKey_W)) c->pos = kly_v3_add(c->pos, kly_v3_scale(f, sp));
        if (igIsKeyDown_Nil(ImGuiKey_S)) c->pos = kly_v3_sub(c->pos, kly_v3_scale(f, sp));
        if (igIsKeyDown_Nil(ImGuiKey_D)) c->pos = kly_v3_add(c->pos, kly_v3_scale(r, sp));
        if (igIsKeyDown_Nil(ImGuiKey_A)) c->pos = kly_v3_sub(c->pos, kly_v3_scale(r, sp));
        if (igIsKeyDown_Nil(ImGuiKey_E)) c->pos.y += sp;
        if (igIsKeyDown_Nil(ImGuiKey_Q)) c->pos.y -= sp;
    }
    if (igIsMouseDown_Nil(ImGuiMouseButton_Middle)) {
        KlyVec3 f = cam_forward(c), r = kly_v3_norm(kly_v3_cross(f, kly_v3(0, 1, 0))), u = kly_v3_cross(r, f);
        float k = 0.05f;
        c->pos = kly_v3_add(c->pos, kly_v3_add(kly_v3_scale(r, -io->MouseDelta.x * k), kly_v3_scale(u, io->MouseDelta.y * k)));
    }
    if (io->MouseWheel != 0.0f && igIsMouseDown_Nil(ImGuiMouseButton_Right)) {
        /* while flying the wheel sets the fly speed: a fifth per notch */
        c->speed = KLY_CLAMP(c->speed * powf(1.2f, io->MouseWheel), 1.0f, 500.0f);
        ed->vp.speed_shown = 1.5f;
    } else if (io->MouseWheel != 0.0f) {
        c->pos = kly_v3_add(c->pos, kly_v3_scale(cam_forward(c), io->MouseWheel * 3.0f));
    }
}

float kly_editor_fly_speed(const KlyEditor *ed) { return ed->vp.cam.speed; }

/* ---- panel ---- */

/* A colour channel 0..255 from v (clamped; not a number is 0). */
static uint32_t light_channel(float v) { return v > 0.0f ? (v < 1.0f ? (uint32_t)(v * 255.0f) : 255u) : 0u; }

static void overlays(KlyEditor *ed, ImDrawList *dl) {
    KlyWorld *w = ed->zones.world;
    if (!w) return;
    /* Grid on the active zone's floor (per-world unit, every 8 units). */
    KlyAabb core;
    if (ed->zones.implicit) {
        KlyIVec3 cs = kly_world_cell_size(w);
        core = (KlyAabb){ kly_v3(0, 0, 0), kly_v3((float)cs.x, (float)cs.y, (float)cs.z) };
    } else {
        core = kly_world_zone_bounds(w, ed->zones.active, KLY_REGION_CORE);
    }
    if (ed->vp.show_grid) {
        float step = kly_snap_unit(ed->vp.snap.grid_unit, ed->vp.snap.tool_unit) * 8.0f;
        ImU32 gc = ed_alpha(tc(ed, ED_COL_BORDER), 0.6f);
        for (float x = core.min.x; x <= core.max.x + 1e-3f; x += step)
            line3(ed, dl, kly_v3(x, core.min.y, core.min.z), kly_v3(x, core.min.y, core.max.z), gc, 1.0f, 0);
        for (float z = core.min.z; z <= core.max.z + 1e-3f; z += step)
            line3(ed, dl, kly_v3(core.min.x, core.min.y, z), kly_v3(core.max.x, core.min.y, z), gc, 1.0f, 0);
    }
    /* Neighbours: Full faint tint outline, LOD desaturated outline. */
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->key == ed->zones.active || r->tier == KLY_EDITOR_TIER_NONE) continue;
        KlyWorld *rw = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &rw) || rw != w) continue;
        KlyAabb b = aabb_offset(kly_world_zone_bounds(w, r->key, KLY_REGION_CORE), ed_zone_offset(ed, r->anchor));
        ImU32 col = r->tier == KLY_EDITOR_TIER_FULL ? ed_alpha(tc(ed, ED_COL_TIER_FULL), 0.55f) : ed_alpha(tc(ed, ED_COL_TIER_LOD), 0.45f);
        box3(ed, dl, b, col, 1.0f, 0);
    }
    /* Active zone: solid accent core, dashed placement limit. */
    box3(ed, dl, core, tc(ed, ED_COL_ACCENT), 2.5f, 0);
    if (!ed->zones.implicit) {
        KlyAabb lim = kly_world_zone_bounds(w, ed->zones.active, KLY_REGION_LIMIT);
        box3(ed, dl, lim, ed_alpha(tc(ed, ED_COL_LIMIT), 0.8f), 1.5f, 6.0f);
    }
    /* Blocked drag: the limit face in red. */
    if (ed->vp.blocked_faces) {
        for (uint32_t f = 0; f < 6; f++)
            if (ed->vp.blocked_faces & (1u << f))
                face3(ed, dl, ed->vp.blocked_box, f, ed_alpha(tc(ed, ED_COL_BLOCKED), 0.28f), tc(ed, ED_COL_BLOCKED));
    }
    /* Lights (KlyLight): a small star in their colour; the selected one's
     * range as three circles, a spot's cone as four edges. */
    kly_vec_foreach(Pickable, p, &g_pick) {
        const KlyLight *l = kly_get(ed->ecs, p->e, KlyLight);
        if (!l) continue;
        KlyVec3 c = kly_v3(p->model.m[12], p->model.m[13], p->model.m[14]);
        KlyVec3 lc = kly_v3_len2(l->color) > 0 ? l->color : kly_v3(1, 1, 1);
        float mx = fmaxf(fmaxf(lc.x, lc.y), fmaxf(lc.z, 1e-3f));
        ImU32 col = ed_rgba(light_channel(lc.x / mx) << 24 | light_channel(lc.y / mx) << 16 | light_channel(lc.z / mx) << 8 | 0xe6u);
        static const KlyVec3 axes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        for (int a = 0; a < 3; a++)
            line3(ed, dl, kly_v3_sub(c, kly_v3_scale(axes[a], 0.3f)), kly_v3_add(c, kly_v3_scale(axes[a], 0.3f)), col, 2.0f, 0);
        if (p->e != ed->selected) continue;
        float range = l->range > 0 ? l->range : 10.0f;
        ImU32 rc = ed_alpha(col, 0.5f);
        KlyVec3 fwd = kly_v3_norm(kly_v3(-p->model.m[8], -p->model.m[9], -p->model.m[10]));
        if (l->type == 1 && kly_v3_len2(fwd) > 0) {
            float outer = (l->outer_angle > 0 ? l->outer_angle : 40.0f) * KLY_DEG2RAD;
            KlyVec3 u = kly_v3_norm(kly_v3_cross(fwd, fabsf(fwd.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0)));
            KlyVec3 v = kly_v3_cross(fwd, u);
            KlyVec3 tip = kly_v3_add(c, kly_v3_scale(fwd, range * cosf(outer)));
            float rr = range * sinf(outer);
            KlyVec3 prev = kly_v3_add(tip, kly_v3_scale(u, rr));
            for (int k = 1; k <= 32; k++) {
                float t = 2.0f * KLY_PI * (float)k / 32.0f;
                KlyVec3 q = kly_v3_add(tip, kly_v3_add(kly_v3_scale(u, rr * cosf(t)), kly_v3_scale(v, rr * sinf(t))));
                line3(ed, dl, prev, q, rc, 1.0f, 0);
                if (k % 8 == 0) line3(ed, dl, c, q, rc, 1.0f, 0);
                prev = q;
            }
        } else {
            for (int a = 0; a < 3; a++) {
                KlyVec3 u = axes[a], v = axes[(a + 1) % 3];
                KlyVec3 prev = kly_v3_add(c, kly_v3_scale(u, range));
                for (int k = 1; k <= 48; k++) {
                    float t = 2.0f * KLY_PI * (float)k / 48.0f;
                    KlyVec3 q = kly_v3_add(c, kly_v3_add(kly_v3_scale(u, range * cosf(t)), kly_v3_scale(v, range * sinf(t))));
                    line3(ed, dl, prev, q, rc, 1.0f, 4.0f);
                    prev = q;
                }
            }
        }
    }
    /* The selected Sound Emitter (spatial): full volume inside the solid
     * sphere (min distance), silent past the dashed one (max distance);
     * each as three circles. */
    if (ed->vp.sound_radius[1] > 0) {
        ImU32 sc = tc(ed, ED_COL_ACCENT);
        static const KlyVec3 sax[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        for (int s = 0; s < 2; s++) {
            float rad = ed->vp.sound_radius[s];
            ImU32 col = ed_alpha(sc, s ? 0.45f : 0.8f);
            for (int a = 0; a < 3; a++) {
                KlyVec3 u = sax[a], v = sax[(a + 1) % 3], c = ed->vp.sound_pos;
                KlyVec3 prev = kly_v3_add(c, kly_v3_scale(u, rad));
                for (int k = 1; k <= 64; k++) {
                    float t = 2.0f * KLY_PI * (float)k / 64.0f;
                    KlyVec3 q = kly_v3_add(c, kly_v3_add(kly_v3_scale(u, rad * cosf(t)), kly_v3_scale(v, rad * sinf(t))));
                    line3(ed, dl, prev, q, col, s ? 1.0f : 1.5f, s ? 6.0f : 0);
                    prev = q;
                }
            }
        }
    }
    /* Selection outline and gizmo. */
    if (ed->selected && kly_entity_alive(ed->ecs, ed->selected)) {
        kly_vec_foreach(Pickable, p, &g_pick) {
            if (p->e != ed->selected) continue;
            KlyAabb b = kly_aabb_transform((KlyAabb){ kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0.5f, 0.5f, 0.5f) }, p->model);
            box3(ed, dl, b, tc(ed, ED_COL_ACCENT_HOVER), 1.5f, 0);
            if (p->zone == ed->zones.active && !ed_anim_pose_active(ed))
                gizmo_draw(ed, dl, kly_v3(p->model.m[12], p->model.m[13], p->model.m[14]));
        }
    }
    ed_anim_viewport_overlay(ed, dl);
    ed_anim_spline_overlay(ed, dl);
    ed_build_overlay(ed, dl);
    ed_terrain_overlay(ed, dl);
    ed_portal_overlay(ed, dl);
    ed_fields_overlay(ed, dl);
}

void ed_viewport_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    ImVec2 pos = igGetCursorScreenPos(), avail = igGetContentRegionAvail();
    EdViewport *vp = &ed->vp;
    vp->x = pos.x;
    vp->y = pos.y;
    vp->w = KLY_MAX(avail.x, 16.0f);
    vp->h = KLY_MAX(avail.y, 16.0f);
    ImDrawList *dl = igGetWindowDrawList();

    /* Play mode shows the child's image here instead of the scene: no
     * picking, gizmo, build or brush tools until Stop (the play overlay
     * says so). */
    if (ed_play_running(ed) && ed_play_viewport(ed, vp->x, vp->y, vp->w, vp->h)) return;

    uint64_t t0 = kly_time_ns(); // determinism: editor scene timing (presentation only)
    extract(ed);
    ed_fx_scene(ed, &ed->scene); /* the Effects panel's preview */
    ed->scene.width = (uint32_t)vp->w;
    ed->scene.height = (uint32_t)vp->h;
    ed->stats.scene_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    uint64_t tex = ed_gpu_scene_texture(ed->gpu, &ed->scene);
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(vp->w, vp->h), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        ImDrawList_AddRectFilled(dl, pos, ed_v2(pos.x + vp->w, pos.y + vp->h), tc(ed, ED_COL_VIEWPORT_BG), 0, 0);
        igDummy(ed_v2(vp->w, vp->h));
    }
    ed_kui_anchor("viewport.image");
    vp->hovered = igIsItemHovered(0);
    ed_asset_drop_target(ed);
    ImDrawList_PushClipRect(dl, pos, ed_v2(pos.x + vp->w, pos.y + vp->h), true);
    overlays(ed, dl);
    ImDrawList_PopClipRect(dl);
    if (vp->blocked_faces && vp->dragging) blocked_tooltip(ed);

    /* Snapping toolbar, top-left of the viewport. */
    igSetCursorScreenPos(ed_v2(pos.x + 8, pos.y + 8));
    igPushStyleVar_Vec2(ImGuiStyleVar_FramePadding, ed_v2(6, 3));
    igBeginGroup(); /* its rect: a click there is the toolbar's (Input, below) */
    if (kui_icon_button(KUI_ICON_GRID, "Grid snapping", vp->snap.grid)) vp->snap.grid = !vp->snap.grid;
    igSameLine(0, 4);
    igSetNextItemWidth(70);
    igDragFloat("##unit", &vp->snap.grid_unit, 0.05f, 0.05f, 64.0f, "%.2f m", 0);
    ed_kui_anchor("snap.unit");
    igSameLine(0, 4);
    if (kui_icon_button(KUI_ICON_ROTATE, "Rotation snapping", vp->snap.rotate)) vp->snap.rotate = !vp->snap.rotate;
    igSameLine(0, 4);
    igSetNextItemWidth(60);
    igDragFloat("##rot", &vp->snap.rotate_deg, 1.0f, 1.0f, 90.0f, "%.0f deg", 0);
    ed_kui_anchor("snap.rotate_step");
    igSameLine(0, 4);
    if (kui_icon_button(KUI_ICON_SCALE, "Scale snapping", vp->snap.scale)) vp->snap.scale = !vp->snap.scale;
    ed_kui_anchor("snap.scale");
    igSameLine(0, 4);
    igSetNextItemWidth(56);
    igDragFloat("##scalestep", &vp->snap.scale_step, 0.01f, 0.01f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ed_kui_anchor("snap.scale_step");
    igSameLine(0, 4);
    igSetNextItemWidth(84);
    static const char *modes[] = { "No object snap", "Vertex", "Edge", "Face", "Pivot" };
    if (igBeginCombo("##objsnap", modes[vp->snap.object_mode], 0)) {
        for (uint8_t m = 0; m < 5; m++)
            if (igSelectable_Bool(modes[m], vp->snap.object_mode == m, 0, ed_v2(0, 0))) vp->snap.object_mode = m;
        igEndCombo();
    }
    igSameLine(0, 4);
    if (kui_icon_button(KUI_ICON_MAGNET, "Align to surface", vp->snap.surface_align)) vp->snap.surface_align = !vp->snap.surface_align;
    igSameLine(0, 4);
    if (kui_icon_button(KUI_ICON_GLOBE, "Sky preview (the world's sky behind the scene)", vp->show_sky)) vp->show_sky = !vp->show_sky;
    ed_kui_anchor("viewport.sky");
    igPopStyleVar(1);
    ed_ext_viewport_tools(ed);
    igEndGroup();
    bool over_tools = igIsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (vp->speed_shown > 0.0f) { /* the fly speed, a moment after the wheel changed it */
        char sp[48];
        snprintf(sp, sizeof sp, "Fly speed %.0f m/s", vp->cam.speed);
        ImDrawList_AddText_Vec2(dl, ed_v2(pos.x + 10, pos.y + vp->h - 24), tc(ed, ED_COL_TEXT), sp, NULL);
        ed_kui_anchor_rect("viewport.fly_speed", pos.x + 10, pos.y + vp->h - 24, 140, 18);
        vp->speed_shown -= igGetIO_Nil()->DeltaTime;
    }

    /* Input. */
    EdAnim *anim = ed_anim(ed);
    bool posing = anim && (anim->pose_dragging || anim->ik_dragging || anim->spl.drag);
    if ((!vp->hovered && !vp->dragging && !posing) || vp->drag_scripted) return;
    ImGuiIO *io = igGetIO_Nil();
    camera_input(ed, io->DeltaTime);
    /* a click on the snapping toolbar (controls over the image) is the
     * toolbar's: no pick, no deselect, no tool stroke. Its own rect, this
     * frame: the hovered id can still be a control in another panel that
     * the click just left (ImGui settles hover a frame late), which would
     * swallow the click here. Not "any item active": a press on the image
     * makes the window's move id active, and a handle drag goes on. */
    if (!vp->dragging && !posing && over_tools) return;
    ImVec2 mouse = igGetMousePos();
    KlyVec3 ro, rd;
    ed_viewport_ray(ed, mouse.x, mouse.y, &ro, &rd);
    if (ed_ext_viewport_input(ed, ro, rd, igIsMouseClicked_Bool(0, false), igIsMouseDown_Nil(0))) return;
    if (ed_build_tool_active(ed)) {
        ed_build_viewport_input(ed, ro, rd, igIsMouseClicked_Bool(0, false), igIsMouseDown_Nil(0), igIsMouseReleased_Nil(0));
        return;
    }
    if (ed_terrain_tool_active(ed)) {
        ed_terrain_viewport_input(ed, ro, rd, igIsMouseClicked_Bool(0, false), igIsMouseDown_Nil(0), igIsMouseReleased_Nil(0));
        return;
    }
    if (!vp->dragging && ed_anim_spline_viewport_input(ed, ro, rd, mouse.x, mouse.y)) return; /* spline points */
    if (!vp->dragging && ed_anim_viewport_input(ed, ro, rd, mouse.x, mouse.y)) return; /* pose mode */
    if (vp->dragging) {
        if (igIsMouseDown_Nil(0)) {
            drag_update(ed, ro, rd, io->MouseDelta);
        } else {
            drag_end(ed);
        }
        return;
    }
    if (igIsMouseClicked_Bool(0, false) && ed_fields_picking(ed)) {
        ed_fields_pick_click(ed, ro, rd); /* "pick position" of a point field */
        return;
    }
    if (igIsMouseClicked_Bool(0, false) && ed_portal_link_picking(ed)) {
        KlyZoneKey zone = 0;
        KlyEntity hit = pick(ed, ro, rd, &zone);
        if (hit) ed_portal_link_pick(ed, hit); /* the link tool: any loaded zone's portal */
        return;
    }
    if (ed_fields_viewport_input(ed, ro, rd, mouse.x, mouse.y, igIsMouseClicked_Bool(0, false), igIsMouseDown_Nil(0)))
        return; /* a box field's face handle */
    if (igIsMouseClicked_Bool(0, false) && ed_ref_picking_entity(ed)) {
        /* An Inspector reference pick: the entity clicked is the value
         * (any loaded zone's), the selection stays. */
        KlyZoneKey zone = 0;
        KlyEntity hit = pick(ed, ro, rd, &zone);
        if (hit) ed_ref_pick_entity(ed, hit);
        return;
    }
    if (igIsMouseClicked_Bool(0, false)) {
        /* Gizmo first, then picking. */
        if (ed->selected && ed_entity_zone(ed, ed->selected) == ed->zones.active) {
            const KlyTransform *t = kly_get(ed->ecs, ed->selected, KlyTransform);
            int axis = -1;
            kly_vec_foreach(Pickable, p, &g_pick) if (p->e == ed->selected) axis = gizmo_hit(ed, kly_v3(p->model.m[12], p->model.m[13], p->model.m[14]), mouse);
            if (t && axis >= 0) {
                drag_begin(ed, axis, ro, rd);
                return;
            }
        }
        KlyZoneKey zone = 0;
        KlyEntity hit = pick(ed, ro, rd, &zone);
        if (!hit) {
            ed->selected = 0;
        } else if (zone == ed->zones.active) {
            ed->selected = hit;
        } else {
            /* Locked: belongs to another zone. */
            char id[KLY_ZONE_ID_MAX];
            kly_zone_id_format(kly_world_zone_anchor(ed->zones.world, zone), id, sizeof id);
            const char *dn = kly_world_zone_display_name(ed->zones.world, zone);
            snprintf(ed->message, sizeof ed->message,
                     KUI_ICON_LOCK "  \"%s\" belongs to zone %s (%s).\nEntities from other zones are locked.",
                     kly_entity_name(ed->ecs, hit) ? kly_entity_name(ed->ecs, hit) : "Entity", dn && dn[0] ? dn : id, id);
            vp->locked_click = hit;
            vp->locked_zone = zone;
        }
    }
}

/* Automation: drives a gizmo drag along an axis by a world distance, through
 * the same code path as the mouse (begin / update / end). */
void kly_editor_scale_selected(KlyEditor *ed, int axis, float ratio, bool end) {
    const KlyTransform *t = kly_get(ed->ecs, ed->selected, KlyTransform);
    if (!t || axis < 0 || axis > 2) return;
    KlyVec3 ro = kly_v3_add(t->pos, kly_v3(3.0f, 7.0f, 11.0f));
    if (!ed->vp.dragging) {
        /* grabbed one metre out along the axis */
        KlyVec3 rd = kly_v3_norm(kly_v3_sub(kly_v3_add(t->pos, axis_dir(axis)), ro));
        ed->vp.gizmo = ED_GIZMO_SCALE;
        drag_begin(ed, axis, ro, rd);
        ed->vp.drag_scripted = true;
    }
    float grab = kly_v3_dot(kly_v3_sub(ed->vp.drag_grab, ed->vp.drag_start_pos), axis_dir(axis));
    KlyVec3 target = kly_v3_add(ed->vp.drag_start_pos, kly_v3_scale(axis_dir(axis), grab * ratio));
    drag_update(ed, ro, kly_v3_norm(kly_v3_sub(target, ro)), ed_v2(0, 0));
    if (end) drag_end(ed);
}

void kly_editor_drag_selected(KlyEditor *ed, int axis, float distance, bool end) {
    const KlyTransform *t = kly_get(ed->ecs, ed->selected, KlyTransform);
    if (!t) return;
    KlyVec3 p = t->pos;
    /* A ray from above-ish through the target point on the axis. */
    KlyVec3 ro = kly_v3_add(p, kly_v3(3.0f, 7.0f, 11.0f));
    if (!ed->vp.dragging) {
        KlyVec3 rd = kly_v3_norm(kly_v3_sub(p, ro));
        ed->vp.gizmo = ED_GIZMO_MOVE;
        drag_begin(ed, axis, ro, rd);
        ed->vp.drag_scripted = true;
    }
    KlyVec3 target = kly_v3_add(ed->vp.drag_grab, kly_v3_scale(axis_dir(axis), distance));
    KlyVec3 rd = kly_v3_norm(kly_v3_sub(target, ro));
    drag_update(ed, ro, rd, ed_v2(0, 0));
    if (ed->vp.blocked_faces) blocked_text(ed);
    if (end) drag_end(ed);
}

