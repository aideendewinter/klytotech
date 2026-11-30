/* Generates examples/jac: Jac's first session as far as the engine goes
 * today. Everything is text (KDL, and glTF with embedded base64 buffers),
 * and the output is a pure function of this file, so regenerating gives
 * the same bytes.
 *
 *   project.kproj        "Jac's First Session": worlds Main and Outdoors
 *   input.kdl            move_x / move_y / move_z / jump
 *   tilesets/            interior kit (Room tool: walls, doors, floors,
 *                        ceilings) and a terrain kit
 *   assets/kit/          one glTF mesh per tile, plus a crate; .kmeta sidecars
 *   worlds/Main          32 x 16 x 32 m interior cells: "Entrance Hall",
 *                        "Gallery" and "Library", three rooms painted with
 *                        the Room tool and joined by doors
 *   worlds/Outdoors      64 x 32 x 64 m cells: a 3 x 3 grid of zones with
 *                        one heightfield terrain tile per zone footprint
 *                        (terrain/<column>.kterr): a level meadow in a bowl of
 *                        rolling hills, a dirt path, rocky slopes, and
 *                        foliage scattered into the zones it stands in
 *   Both worlds' .kworld carry an `environment`: an afternoon sky with
 *   drifting clouds and the painterly grade (and a light haze outdoors);
 *   warm lamps (KlyLight) light the Entrance Hall.
 *
 * Steps 9 and 10:
 *   assets/kit/portal    a frame with a KLY_PORTAL face; one portal in the
 *                        Entrance Hall and one in the Meadow, linked across
 *                        worlds in links.klinks
 *   worlds/Spirit        the spirit world, paired with Main (same cells)
 *   assets/fx/           shift_death.kfx, the death sequence's blend
 *   src/jac_game/        the game module (project.kproj lists it): the
 *                        player controller, the doors (one entity per door
 *                        tile of the solve) and the death trigger by the
 *                        Meadow's pond, which shifts Jac to the Spirit world
 *   ui/hud.kui           the HUD, bound to the player's JacVitals
 *   assets/characters/jac.kchar  Jac, made in the character creator; the
 *                        game module gives the player this look
 *                        (KlyCharacterAsset), the runtime bakes it
 *
 * Animation:
 *   assets/kit/greeter   a skinned figure (joints Hips > Shoulder > Forearm)
 *                        with a "smile" morph target and a looping "wave"
 *                        animation: cubic-spline shoulder (an ease in and
 *                        out), linear forearm sway, stepped smile weight
 *   assets/kit/swing_door  a frame with a rigid door node and an "open"
 *                        animation (cubic-spline swing about the hinge)
 *   The greeter stands in the Entrance Hall; animated entities aren't part
 *   of the zone's static batch.
 *
 * Animation graphs, timelines and cameras:
 *   assets/anim/greeter.kgraph  the greeter's animator (animation graph type):
 *                        idle <-> wave on the `near` parameter (the game
 *                        module sets it when Jac comes within 4 m), the wave
 *                        a 1D blend tree on `distance` between the full wave
 *                        and a small one (greeter_idle / greeter_wave_small
 *                        .kanim clips next to it)
 *   assets/anim/intro_dolly.kspline  the intro camera's dolly track
 *   assets/cutscenes/intro.ktimeline  the intro cutscene (5 s): a dolly
 *                        shot overriding the main camera and easing back to
 *                        the player's, the greeter's wave over its animator,
 *                        the dolly's path position on a property track, and
 *                        "greet" / "intro_done" signals
 *   In the Entrance Hall: the main camera (a camera brain view 0 follows,
 *   once the game module takes over), the player's third-person camera
 *   (collision with the walls, follows Jac through the portal), the intro's
 *   dolly camera and the director that plays the intro at the start.
 *
 * Shader-graph materials (assets/materials/, kly/shader_graph.h):
 *   pond_water.kgraph    transparent water: deep and shallow colours mixed by
 *                        a fresnel, two scrolling gradient noises bending the
 *                        normal, world-space vertex waves from time
 *   portal_glow.kgraph   the portal frames: stone with an emissive glow that
 *                        pulses (a "pulse" subgraph) in scrolling bands (a
 *                        custom Slang node)
 *   pond_water.kmat / portal_glow.kmat  their materials (parameter
 *                        overrides), on the Meadow's pond surface and on both
 *                        portal frames (KlyStaticMesh.material) */
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/timeline.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/render.h"
#include "kly/shader_graph.h"
#include "kly/terrain.h"
#include "kly/tilebuild.h"
#include "kly/world.h"

#include <stdio.h>

bool kly_example_jac_generate(const char *dir);

/* ---- files ---- */

static bool put(const char *root, const char *rel, const char *text, size_t len) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, rel);
    KlyStr d = kly_path_dirname(kly_sb_str(&p));
    char *ds = kly_strndup(d.ptr, d.len);
    kly_fs_mkdirs(ds);
    kly_free(ds);
    bool ok = kly_fs_write(kly_sb_cstr(&p), text, len);
    if (!ok) kly_log_error("example: can't write %s", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool put_sb(const char *root, const char *rel, const KlyStrBuf *sb) {
    return put(root, rel, kly_sb_cstr(sb), sb->len);
}

/* ---- glTF boxes ---- */

typedef struct Box {
    float x0, y0, z0, x1, y1, z1;
} Box;

typedef struct Kit {
    const char *name;
    float color[3];
    Box boxes[6];
    uint32_t count;
    bool portal;           /* adds a second primitive: the KLY_PORTAL face (portal_face below) */
} Kit;

/* The portal's face: x -1..1, y -0.3..2.8 at z = 0, facing +Z (its front).
 * It reaches below the floor so a walker's centre (its feet) crosses inside. */
static const float portal_face[4][3] = { { -1, -0.3f, 0 }, { 1, -0.3f, 0 }, { 1, 2.8f, 0 }, { -1, 2.8f, 0 } };

static const Kit kits[] = {
    { "wall", { 0.85f, 0.8f, 0.7f }, { { -1, 0, -0.2f, 1, 4, 0.2f } }, 1 },
    { "wall_window", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, 1, 1.2f, 0.2f }, { -1, 2.6f, -0.2f, 1, 4, 0.2f }, { -1, 1.2f, -0.2f, -0.6f, 2.6f, 0.2f },
        { 0.6f, 1.2f, -0.2f, 1, 2.6f, 0.2f } }, 4 },
    { "wall_corner", { 0.85f, 0.8f, 0.7f }, { { -0.2f, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 2 },
    { "wall_t", { 0.85f, 0.8f, 0.7f }, { { -1, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 2 },
    { "wall_x", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, -1, 0.2f, 4, -0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 3 },
    { "wall_end", { 0.85f, 0.8f, 0.7f }, { { -0.2f, 0, -0.2f, 1, 4, 0.2f } }, 1 },
    { "pillar", { 0.75f, 0.72f, 0.65f }, { { -0.3f, 0, -0.3f, 0.3f, 4, 0.3f } }, 1 },
    { "wall_door", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, -0.5f, 4, 0.2f }, { 0.5f, 0, -0.2f, 1, 4, 0.2f }, { -0.5f, 2.6f, -0.2f, 0.5f, 4, 0.2f } }, 3 },
    { "floor", { 0.55f, 0.38f, 0.22f }, { { -1, 0, -1, 1, 0.2f, 1 } }, 1 },
    { "ceiling", { 0.95f, 0.95f, 0.92f }, { { -1, 3.8f, -1, 1, 4, 1 } }, 1 },
    { "door", { 0.4f, 0.25f, 0.12f }, { { -0.5f, 0, -0.05f, 0.5f, 2.6f, 0.05f } }, 1 },
    { "grass", { 0.3f, 0.6f, 0.25f }, { { -2, -0.5f, -2, 2, 0, 2 } }, 1 },
    { "flowers", { 0.35f, 0.62f, 0.3f },
      { { -2, -0.5f, -2, 2, 0, 2 }, { -1, 0, -1, -0.8f, 0.3f, -0.8f }, { 0.6f, 0, 0.4f, 0.8f, 0.3f, 0.6f } }, 3 },
    { "pond", { 0.2f, 0.4f, 0.7f }, { { -2, -0.6f, -2, 2, -0.2f, 2 } }, 1 },
    { "crate", { 0.6f, 0.45f, 0.25f }, { { -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f } }, 1 },
    { "portal", { 0.35f, 0.3f, 0.45f },
      { { -1.25f, 0, -0.1f, -1.05f, 3, 0.1f }, { 1.05f, 0, -0.1f, 1.25f, 3, 0.1f }, { -1.25f, 2.8f, -0.1f, 1.25f, 3, 0.1f } },
      3, true },
};

typedef KlyVec(uint8_t) ByteVec;

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void base64(KlyStrBuf *sb, const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        kly_sb_append_char(sb, b64[(v >> 18) & 63]);
        kly_sb_append_char(sb, b64[(v >> 12) & 63]);
        kly_sb_append_char(sb, i + 1 < n ? b64[(v >> 6) & 63] : '=');
        kly_sb_append_char(sb, i + 2 < n ? b64[v & 63] : '=');
    }
}

static void put_f32(ByteVec *buf, float f) {
    uint8_t b[4];
    memcpy(b, &f, 4); /* glTF buffers are little-endian, like every target */
    for (int i = 0; i < 4; ++i) kly_vec_push(buf, b[i]);
}

static void put_u32(ByteVec *buf, uint32_t v) {
    for (int i = 0; i < 4; ++i) kly_vec_push(buf, (uint8_t)(v >> (8 * i)));
}

static void fmt(KlyStrBuf *sb, float f) {
    char t[32];
    kly_format_float(f, t, sizeof t);
    kly_sb_append_c(sb, t);
}

/* Six faces per box, four vertices each, outward normals, CCW. */
static void kit_gltf(const Kit *k, KlyStrBuf *out) {
    ByteVec pos = { 0 }, nrm = { 0 }, idx = { 0 };
    float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
    uint32_t vcount = 0, icount = 0;
    for (uint32_t b = 0; b < k->count; ++b) {
        const Box *x = &k->boxes[b];
        float lo[3] = { x->x0, x->y0, x->z0 }, hi[3] = { x->x1, x->y1, x->z1 };
        for (int a = 0; a < 3; ++a) {
            mn[a] = KLY_MIN(mn[a], lo[a]);
            mx[a] = KLY_MAX(mx[a], hi[a]);
        }
        for (int axis = 0; axis < 3; ++axis)
            for (int side = 0; side < 2; ++side) {
                int u = (axis + 1) % 3, v = (axis + 2) % 3;
                float n[3] = { 0, 0, 0 };
                n[axis] = side ? 1.0f : -1.0f;
                float corner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
                for (int c = 0; c < 4; ++c) {
                    float p[3];
                    p[axis] = side ? hi[axis] : lo[axis];
                    p[u] = corner[c][0] ? hi[u] : lo[u];
                    p[v] = corner[c][1] ? hi[v] : lo[v];
                    for (int a = 0; a < 3; ++a) put_f32(&pos, p[a]), put_f32(&nrm, n[a]);
                }
                /* (u, v, n) is right-handed: CCW seen from +n on the + side */
                uint32_t q[6] = { 0, 1, 2, 0, 2, 3 }, r[6] = { 0, 2, 1, 0, 3, 2 };
                for (int i = 0; i < 6; ++i) put_u32(&idx, vcount + (side ? q[i] : r[i]));
                vcount += 4;
                icount += 6;
            }
    }
    ByteVec all = { 0 };
    for (uint32_t i = 0; i < pos.len; ++i) kly_vec_push(&all, pos.data[i]);
    for (uint32_t i = 0; i < nrm.len; ++i) kly_vec_push(&all, nrm.data[i]);
    for (uint32_t i = 0; i < idx.len; ++i) kly_vec_push(&all, idx.data[i]);
    /* the portal face: positions, normals and indices after the frame's */
    uint32_t face_at = all.len;
    if (k->portal) {
        for (int c = 0; c < 4; ++c)
            for (int a = 0; a < 3; ++a) put_f32(&all, portal_face[c][a]);
        for (int c = 0; c < 4; ++c) put_f32(&all, 0), put_f32(&all, 0), put_f32(&all, 1);
        uint32_t q[6] = { 0, 1, 2, 0, 2, 3 };
        for (int i = 0; i < 6; ++i) put_u32(&all, q[i]);
    }
    kly_sb_appendf(out, "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klyto-example-jac\"},\n");
    kly_sb_appendf(out, "  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_appendf(out, "  \"nodes\": [{\"name\": \"%s\", \"mesh\": 0}],\n", k->name);
    kly_sb_appendf(out, "  \"meshes\": [{\"name\": \"%s\", \"primitives\": [{\"attributes\": {\"POSITION\": 0, \"NORMAL\": 1}, "
                        "\"indices\": 2, \"material\": 0}%s]}],\n", k->name,
                   k->portal ? ", {\"attributes\": {\"POSITION\": 3, \"NORMAL\": 4}, \"indices\": 5, \"material\": 1}" : "");
    kly_sb_appendf(out, "  \"materials\": [{\"name\": \"%s\", \"pbrMetallicRoughness\": {\"baseColorFactor\": [", k->name);
    for (int i = 0; i < 3; ++i) fmt(out, k->color[i]), kly_sb_append_c(out, ", ");
    kly_sb_appendf(out, "1.0], \"metallicFactor\": 0.0, \"roughnessFactor\": 0.8}}%s],\n",
                   k->portal ? ", {\"name\": \"KLY_PORTAL\"}" : "");
    kly_sb_appendf(out, "  \"accessors\": [\n    {\"bufferView\": 0, \"componentType\": 5126, \"count\": %u, \"type\": \"VEC3\", \"min\": [", vcount);
    for (int i = 0; i < 3; ++i) fmt(out, mn[i]), kly_sb_append_c(out, i < 2 ? ", " : "], \"max\": [");
    for (int i = 0; i < 3; ++i) fmt(out, mx[i]), kly_sb_append_c(out, i < 2 ? ", " : "]},\n");
    kly_sb_appendf(out, "    {\"bufferView\": 1, \"componentType\": 5126, \"count\": %u, \"type\": \"VEC3\"},\n", vcount);
    kly_sb_appendf(out, "    {\"bufferView\": 2, \"componentType\": 5125, \"count\": %u, \"type\": \"SCALAR\"}%s\n", icount,
                   k->portal ? "," : "");
    if (k->portal) {
        kly_sb_appendf(out, "    {\"bufferView\": 3, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\", \"min\": [");
        for (int i = 0; i < 3; ++i) fmt(out, portal_face[0][i]), kly_sb_append_c(out, i < 2 ? ", " : "], \"max\": [");
        for (int i = 0; i < 3; ++i) fmt(out, portal_face[2][i]), kly_sb_append_c(out, i < 2 ? ", " : "]},\n");
        kly_sb_appendf(out, "    {\"bufferView\": 4, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\"},\n");
        kly_sb_appendf(out, "    {\"bufferView\": 5, \"componentType\": 5125, \"count\": 6, \"type\": \"SCALAR\"}\n");
    }
    kly_sb_appendf(out, "  ],\n");
    kly_sb_appendf(out, "  \"bufferViews\": [\n    {\"buffer\": 0, \"byteOffset\": 0, \"byteLength\": %u},\n", pos.len);
    kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u},\n", pos.len, nrm.len);
    kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u}%s\n", pos.len + nrm.len, idx.len,
                   k->portal ? "," : "");
    if (k->portal) {
        kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": 48},\n", face_at);
        kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": 48},\n", face_at + 48);
        kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": 24}\n", face_at + 96);
    }
    kly_sb_appendf(out, "  ],\n");
    kly_sb_appendf(out, "  \"buffers\": [{\"byteLength\": %u, \"uri\": \"data:application/octet-stream;base64,", all.len);
    base64(out, all.data, all.len);
    kly_sb_append_c(out, "\"}]\n}\n");
    kly_vec_free(&pos);
    kly_vec_free(&nrm);
    kly_vec_free(&idx);
    kly_vec_free(&all);
}

/* ---- animated glTF ---- */

/* A tiny glTF writer: one buffer, one buffer view per accessor. */
typedef struct Gltf {
    ByteVec bin;
    KlyStrBuf acc, views;
    uint32_t count;
} Gltf;

static uint32_t gl_accessor(Gltf *g, const void *data, uint32_t bytes, uint32_t count, uint32_t ctype, const char *type,
                            const char *extra) {
    while (g->bin.len & 3) kly_vec_push(&g->bin, 0);
    uint32_t off = g->bin.len;
    for (uint32_t i = 0; i < bytes; ++i) kly_vec_push(&g->bin, ((const uint8_t *)data)[i]);
    if (g->count) kly_sb_append_c(&g->acc, ",\n"), kly_sb_append_c(&g->views, ",\n");
    kly_sb_appendf(&g->views, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u}", off, bytes);
    kly_sb_appendf(&g->acc, "    {\"bufferView\": %u, \"componentType\": %u, \"count\": %u, \"type\": \"%s\"%s}", g->count,
                   ctype, count, type, extra ? extra : "");
    return g->count++;
}

static uint32_t gl_floats(Gltf *g, const float *f, uint32_t count, uint32_t comps) {
    static const char *const types[17] = { 0, "SCALAR", "VEC2", "VEC3", "VEC4", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, "MAT4" };
    return gl_accessor(g, f, count * comps * 4, count, 5126, types[comps], NULL);
}

/* positions need min / max */
static uint32_t gl_positions(Gltf *g, const float *p, uint32_t count) {
    float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
    for (uint32_t i = 0; i < count; ++i)
        for (int a = 0; a < 3; ++a) mn[a] = KLY_MIN(mn[a], p[i * 3 + a]), mx[a] = KLY_MAX(mx[a], p[i * 3 + a]);
    KlyStrBuf e = { 0 };
    kly_sb_append_c(&e, ", \"min\": [");
    for (int a = 0; a < 3; ++a) fmt(&e, mn[a]), kly_sb_append_c(&e, a < 2 ? ", " : "], \"max\": [");
    for (int a = 0; a < 3; ++a) fmt(&e, mx[a]), kly_sb_append_c(&e, a < 2 ? ", " : "]");
    uint32_t r = gl_accessor(g, p, count * 12, count, 5126, "VEC3", kly_sb_cstr(&e));
    kly_sb_free(&e);
    return r;
}

static void gl_finish(Gltf *g, KlyStrBuf *out) {
    kly_sb_appendf(out, "  \"accessors\": [\n%s\n  ],\n", kly_sb_cstr(&g->acc));
    kly_sb_appendf(out, "  \"bufferViews\": [\n%s\n  ],\n", kly_sb_cstr(&g->views));
    kly_sb_appendf(out, "  \"buffers\": [{\"byteLength\": %u, \"uri\": \"data:application/octet-stream;base64,", g->bin.len);
    base64(out, g->bin.data, g->bin.len);
    kly_sb_append_c(out, "\"}]\n}\n");
    kly_vec_free(&g->bin);
    kly_sb_free(&g->acc);
    kly_sb_free(&g->views);
}

/* Appends a box (24 vertices, outward normals) to pos / nrm / idx arrays. */
static void anim_box(float *pos, float *nrm, uint32_t *idx, uint32_t *vc, uint32_t *ic, const float lo[3], const float hi[3]) {
    for (int axis = 0; axis < 3; ++axis)
        for (int side = 0; side < 2; ++side) {
            int u = (axis + 1) % 3, v = (axis + 2) % 3;
            float corner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
            for (int c = 0; c < 4; ++c) {
                float *p = &pos[(*vc + (uint32_t)c) * 3], *n = &nrm[(*vc + (uint32_t)c) * 3];
                p[axis] = side ? hi[axis] : lo[axis];
                p[u] = corner[c][0] ? hi[u] : lo[u];
                p[v] = corner[c][1] ? hi[v] : lo[v];
                n[0] = n[1] = n[2] = 0;
                n[axis] = side ? 1.0f : -1.0f;
            }
            uint32_t q[6] = { 0, 1, 2, 0, 2, 3 }, r[6] = { 0, 2, 1, 0, 3, 2 };
            for (int i = 0; i < 6; ++i) idx[(*ic)++] = *vc + (side ? q[i] : r[i]);
            *vc += 4;
        }
}

/* Quaternion about an axis as x y z w, from the sine and cosine of the
 * half angle (written as literals so regeneration never depends on the
 * platform's sinf). */
static void quat_axis(float *q, int axis, float s, float c) {
    q[0] = q[1] = q[2] = 0.0f;
    q[axis] = s;
    q[3] = c;
}

/* The greeter: legs+torso+head on Hips, upper arm on Shoulder, forearm on
 * Forearm (its inner end blended 50/50 for a smooth elbow). */
static void greeter_gltf(KlyStrBuf *out) {
    enum { BOXES = 5, VMAX = BOXES * 24, IMAX = BOXES * 36 };
    float pos[VMAX * 3], nrm[VMAX * 3], wgt[VMAX * 4];
    uint16_t jnt[VMAX * 4];
    uint32_t idx[IMAX], vc = 0, ic = 0;
    static const float boxes[BOXES][6] = {
        { -0.2f, 0.0f, -0.12f, 0.2f, 0.9f, 0.12f },     /* legs */
        { -0.25f, 0.9f, -0.15f, 0.25f, 1.5f, 0.15f },   /* torso */
        { -0.12f, 1.5f, -0.12f, 0.12f, 1.8f, 0.12f },   /* head */
        { 0.25f, 1.36f, -0.05f, 0.55f, 1.44f, 0.05f },  /* upper arm */
        { 0.55f, 1.37f, -0.04f, 0.85f, 1.43f, 0.04f },  /* forearm */
    };
    for (int b = 0; b < BOXES; ++b) {
        uint32_t first = vc;
        anim_box(pos, nrm, idx, &vc, &ic, &boxes[b][0], &boxes[b][3]);
        for (uint32_t v = first; v < vc; ++v) {
            uint16_t j = b < 3 ? 0 : b == 3 ? 1 : 2;
            float w0 = 1.0f;
            uint16_t j1 = 0;
            if (b == 4 && pos[v * 3] < 0.56f) w0 = 0.5f, j1 = 1; /* elbow */
            jnt[v * 4] = j, jnt[v * 4 + 1] = j1, jnt[v * 4 + 2] = jnt[v * 4 + 3] = 0;
            wgt[v * 4] = w0, wgt[v * 4 + 1] = 1.0f - w0, wgt[v * 4 + 2] = wgt[v * 4 + 3] = 0.0f;
        }
    }
    /* smile: the head's front face (z = +0.12) moves forward and its upper
     * corners up */
    float smile[VMAX * 3];
    memset(smile, 0, sizeof smile);
    for (uint32_t v = 48; v < 72; ++v)
        if (pos[v * 3 + 2] > 0.119f) smile[v * 3 + 2] = 0.03f, smile[v * 3 + 1] = pos[v * 3 + 1] > 1.7f ? 0.02f : 0.0f;
    Gltf g = { 0 };
    uint32_t a_pos = gl_positions(&g, pos, vc), a_nrm = gl_floats(&g, nrm, vc, 3);
    uint32_t a_jnt = gl_accessor(&g, jnt, vc * 8, vc, 5123, "VEC4", NULL), a_wgt = gl_floats(&g, wgt, vc, 4);
    uint32_t a_idx = gl_accessor(&g, idx, ic * 4, ic, 5125, "SCALAR", NULL);
    uint32_t a_smile = gl_positions(&g, smile, vc);
    /* inverse binds: joints at (0,0.9,0), (0.25,1.4,0), (0.55,1.4,0), no rotation */
    float ibm[3][16];
    float jp[3][3] = { { 0, 0.9f, 0 }, { 0.25f, 1.4f, 0 }, { 0.55f, 1.4f, 0 } };
    for (int j = 0; j < 3; ++j) {
        memset(ibm[j], 0, sizeof ibm[j]);
        ibm[j][0] = ibm[j][5] = ibm[j][10] = ibm[j][15] = 1.0f;
        ibm[j][12] = -jp[j][0], ibm[j][13] = -jp[j][1], ibm[j][14] = -jp[j][2];
    }
    uint32_t a_ibm = gl_floats(&g, &ibm[0][0], 3, 16);
    /* wave, 2 s: shoulder cubic spline 0 -> 1.2 rad -> 0 with flat tangents
     * (ease in and out); forearm linear sway; smile stepped */
    float t3[3] = { 0, 1, 2 }, t5[5] = { 0, 0.5f, 1, 1.5f, 2 }, t3s[3] = { 0, 0.5f, 1.5f };
    float sh[3 * 12];
    memset(sh, 0, sizeof sh);
    /* half angles 0, 0.6, 0 rad: in-tangent, value, out-tangent per key */
    static const float ss[3][2] = { { 0, 1 }, { 0.5646424734f, 0.8253356149f }, { 0, 1 } };
    for (int k = 0; k < 3; ++k) quat_axis(&sh[k * 12 + 4], 2, ss[k][0], ss[k][1]);
    /* forearm 0, 0.5, -0.3, 0.5, 0 rad: half angles 0, 0.25, -0.15 */
    static const float fs[5][2] = { { 0, 1 }, { 0.2474039593f, 0.9689124217f }, { -0.1494381325f, 0.9887710779f },
                                    { 0.2474039593f, 0.9689124217f }, { 0, 1 } };
    float fq[5 * 4];
    for (int k = 0; k < 5; ++k) quat_axis(&fq[k * 4], 2, fs[k][0], fs[k][1]);
    float sw[3] = { 0, 1, 0 };
    uint32_t a_t3 = gl_floats(&g, t3, 3, 1), a_sh = gl_floats(&g, sh, 9, 4);
    uint32_t a_t5 = gl_floats(&g, t5, 5, 1), a_fq = gl_floats(&g, fq, 5, 4);
    uint32_t a_t3s = gl_floats(&g, t3s, 3, 1), a_sw = gl_floats(&g, sw, 3, 1);
    kly_sb_append_c(out, "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klyto-example-jac\"},\n");
    kly_sb_append_c(out, "  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_append_c(out, "  \"nodes\": [\n"
                         "    {\"name\": \"Greeter\", \"mesh\": 0, \"skin\": 0, \"children\": [1]},\n"
                         "    {\"name\": \"Hips\", \"translation\": [0.0, 0.9, 0.0], \"children\": [2]},\n"
                         "    {\"name\": \"Shoulder\", \"translation\": [0.25, 0.5, 0.0], \"children\": [3]},\n"
                         "    {\"name\": \"Forearm\", \"translation\": [0.3, 0.0, 0.0]}\n  ],\n");
    kly_sb_appendf(out, "  \"skins\": [{\"name\": \"Rig\", \"joints\": [1, 2, 3], \"skeleton\": 1, \"inverseBindMatrices\": %u}],\n",
                   a_ibm);
    kly_sb_appendf(out,
                   "  \"meshes\": [{\"name\": \"Body\", \"weights\": [0.0], \"extras\": {\"targetNames\": [\"smile\"]}, "
                   "\"primitives\": [{\"attributes\": {\"POSITION\": %u, \"NORMAL\": %u, \"JOINTS_0\": %u, \"WEIGHTS_0\": %u}, "
                   "\"indices\": %u, \"material\": 0, \"targets\": [{\"POSITION\": %u}]}]}],\n",
                   a_pos, a_nrm, a_jnt, a_wgt, a_idx, a_smile);
    kly_sb_append_c(out, "  \"materials\": [{\"name\": \"Greeter\", \"pbrMetallicRoughness\": {\"baseColorFactor\": "
                         "[0.85, 0.55, 0.35, 1.0], \"metallicFactor\": 0.0, \"roughnessFactor\": 0.7}}],\n");
    kly_sb_appendf(out,
                   "  \"animations\": [{\"name\": \"wave\", \"samplers\": [\n"
                   "    {\"input\": %u, \"output\": %u, \"interpolation\": \"CUBICSPLINE\"},\n"
                   "    {\"input\": %u, \"output\": %u, \"interpolation\": \"LINEAR\"},\n"
                   "    {\"input\": %u, \"output\": %u, \"interpolation\": \"STEP\"}],\n"
                   "    \"channels\": [{\"sampler\": 0, \"target\": {\"node\": 2, \"path\": \"rotation\"}},\n"
                   "      {\"sampler\": 1, \"target\": {\"node\": 3, \"path\": \"rotation\"}},\n"
                   "      {\"sampler\": 2, \"target\": {\"node\": 0, \"path\": \"weights\"}}]}],\n",
                   a_t3, a_sh, a_t5, a_fq, a_t3s, a_sw);
    gl_finish(&g, out);
}

/* A door frame with a rigid door node hinged at x = -0.5, opening 90
 * degrees in 1.5 s (cubic spline with flat tangents: eases in and out). */
static void door_gltf(KlyStrBuf *out) {
    float pos[48 * 3], nrm[48 * 3];
    uint32_t idx[72], vc = 0, ic = 0;
    static const float frame[6] = { -0.6f, 2.0f, -0.08f, 0.6f, 2.15f, 0.08f };
    static const float panel[6] = { 0.0f, 0.0f, -0.03f, 1.0f, 2.0f, 0.03f };
    anim_box(pos, nrm, idx, &vc, &ic, &frame[0], &frame[3]);
    uint32_t frame_v = vc, frame_i = ic;
    anim_box(pos, nrm, idx, &vc, &ic, &panel[0], &panel[3]);
    for (uint32_t i = frame_i; i < ic; ++i) idx[i] -= frame_v;
    Gltf g = { 0 };
    uint32_t a_fp = gl_positions(&g, pos, frame_v), a_fn = gl_floats(&g, nrm, frame_v, 3);
    uint32_t a_fi = gl_accessor(&g, idx, frame_i * 4, frame_i, 5125, "SCALAR", NULL);
    uint32_t a_pp = gl_positions(&g, pos + frame_v * 3, vc - frame_v), a_pn = gl_floats(&g, nrm + frame_v * 3, vc - frame_v, 3);
    uint32_t a_pi = gl_accessor(&g, idx + frame_i, (ic - frame_i) * 4, ic - frame_i, 5125, "SCALAR", NULL);
    float t[2] = { 0, 1.5f }, q[2 * 12];
    memset(q, 0, sizeof q);
    quat_axis(&q[4], 1, 0.0f, 1.0f);
    quat_axis(&q[16], 1, -0.7071067812f, 0.7071067812f); /* -90 degrees about Y */
    uint32_t a_t = gl_floats(&g, t, 2, 1), a_q = gl_floats(&g, q, 6, 4);
    kly_sb_append_c(out, "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klyto-example-jac\"},\n");
    kly_sb_append_c(out, "  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_append_c(out, "  \"nodes\": [\n"
                         "    {\"name\": \"Frame\", \"mesh\": 0, \"children\": [1]},\n"
                         "    {\"name\": \"Door\", \"mesh\": 1, \"translation\": [-0.5, 0.0, 0.0]}\n  ],\n");
    kly_sb_appendf(out,
                   "  \"meshes\": [{\"name\": \"Frame\", \"primitives\": [{\"attributes\": {\"POSITION\": %u, \"NORMAL\": %u}, "
                   "\"indices\": %u, \"material\": 0}]},\n"
                   "    {\"name\": \"Panel\", \"primitives\": [{\"attributes\": {\"POSITION\": %u, \"NORMAL\": %u}, "
                   "\"indices\": %u, \"material\": 0}]}],\n",
                   a_fp, a_fn, a_fi, a_pp, a_pn, a_pi);
    kly_sb_append_c(out, "  \"materials\": [{\"name\": \"Door\", \"pbrMetallicRoughness\": {\"baseColorFactor\": "
                         "[0.45, 0.3, 0.2, 1.0], \"metallicFactor\": 0.0, \"roughnessFactor\": 0.8}}],\n");
    kly_sb_appendf(out,
                   "  \"animations\": [{\"name\": \"open\", \"samplers\": [{\"input\": %u, \"output\": %u, "
                   "\"interpolation\": \"CUBICSPLINE\"}],\n"
                   "    \"channels\": [{\"sampler\": 0, \"target\": {\"node\": 1, \"path\": \"rotation\"}}]}],\n",
                   a_t, a_q);
    gl_finish(&g, out);
}

/* Stable GUID per asset path, so references survive regeneration. */
static uint64_t asset_guid(const char *rel) { return kly_hash_cstr(rel) | 1u; }

static bool write_assets(const char *root) {
    bool ok = true;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kits); ++i) {
        char rel[96], meta[160];
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf", kits[i].name);
        KlyStrBuf sb = { 0 };
        kit_gltf(&kits[i], &sb);
        ok = ok && put_sb(root, rel, &sb);
        kly_sb_free(&sb);
        /* hash 0: the asset database fills in the content hash on first scan */
        snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"model\" hash=0\n",
                 (unsigned long long)asset_guid(rel + strlen("assets/")));
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf.kmeta", kits[i].name);
        ok = ok && put(root, rel, meta, strlen(meta));
    }
    static const char *const animated[2] = { "kit/greeter.gltf", "kit/swing_door.gltf" };
    for (int i = 0; i < 2; ++i) {
        char rel[96], meta[160];
        snprintf(rel, sizeof rel, "assets/%s", animated[i]);
        KlyStrBuf sb = { 0 };
        if (i == 0) greeter_gltf(&sb);
        else door_gltf(&sb);
        ok = ok && put_sb(root, rel, &sb);
        kly_sb_free(&sb);
        snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"model\" hash=0\n",
                 (unsigned long long)asset_guid(animated[i]));
        snprintf(rel, sizeof rel, "assets/%s.kmeta", animated[i]);
        ok = ok && put(root, rel, meta, strlen(meta));
    }
    return ok;
}

/* ---- tilesets ---- */

static bool interior_tileset(KlyTileset *ts) {
    /* The built-in kit with 4 m storeys (cell sizes are powers of two) and
     * the glTF meshes above. */
    KlyStrBuf src = { 0 };
    const char *t = kly_tileset_example_text();
    for (const char *p = t; *p;) {
        if (strncmp(p, "grid 2.0 3.0 2.0", 16) == 0) {
            kly_sb_append_c(&src, "grid 2.0 4.0 2.0");
            p += 16;
        } else if (strncmp(p, ".glb", 4) == 0) {
            kly_sb_append_c(&src, ".gltf");
            p += 4;
        } else {
            kly_sb_append_char(&src, *p++);
        }
    }
    KlyTilesetError err;
    bool ok = kly_tileset_parse(ts, kly_sb_str(&src), &err);
    if (!ok) kly_log_error("example: interior tileset line %u: %s", err.line, err.msg);
    kly_sb_free(&src);
    return ok;
}

static const char terrain_text[] =
    "tileset \"terrain\" version=1 {\n"
    "    grid 4.0 4.0 4.0\n"
    "    socket \"g\"\n"
    "    socket \"w\"\n"
    "    socket \"v\" vertical=#true\n"
    "    compat \"g\" \"w\"\n"
    "    tile \"grass\" mesh=\"kit/grass.gltf\" weight=20 { faces sides=\"g\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"flowers\" mesh=\"kit/flowers.gltf\" weight=5 { faces sides=\"g\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"pond\" mesh=\"kit/pond.gltf\" weight=3 { faces sides=\"w\" top=\"v\" bottom=\"v\"; }\n"
    "}\n";

/* ---- zones ---- */

typedef struct ZoneOwner {
    KlyWorld *w;
    int32_t per[3];
} ZoneOwner;

static int32_t floor_div(int32_t a, int32_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

static uint64_t owner(void *user, int32_t x, int32_t y, int32_t z) {
    ZoneOwner *o = user;
    return kly_world_zone_at_cell(o->w, kly_iv3(floor_div(x, o->per[0]), floor_div(y, o->per[1]), floor_div(z, o->per[2])));
}

/* ---- steps 9 and 10: portals, doors, the death trigger, the spirit world ---- */

#define PORTAL_HALL_GUID 0x4a41430000000300ull
#define PORTAL_MEADOW_GUID 0x4a41430000000301ull
#define DEATH_ZONE_GUID 0x4a41430000000302ull
#define POND_WATER_GUID 0x4a41430000000303ull
#define DOOR_GUID_BASE 0x4a41430000000310ull
#define SPIRIT_GUID_BASE 0x4a41430000000400ull
#define GREETER_GUID 0x4a41430000000500ull
#define SWING_DOOR_GUID 0x4a41430000000510ull
#define MAIN_CAMERA_GUID 0x4a41430000000600ull
#define PLAYER_CAMERA_GUID 0x4a41430000000601ull
#define INTRO_CAMERA_GUID 0x4a41430000000602ull
#define INTRO_DIRECTOR_GUID 0x4a41430000000603ull
#define HALL_LAMP_GUID 0x4a41430000000700ull
#define JAC_GUID 0x706c617965720001ull /* KLY_RUNTIME_PLAYER_GUID */

/* ---- animation graphs, timelines, cameras ---- */

static bool put_meta(const char *root, const char *rel) {
    char meta[160], path[160];
    KlyStr ext = kly_path_extension(kly_str(rel));
    const char *type = kly_str_eq(ext, kly_str("kgraph")) ? "graph" : kly_str_eq(ext, kly_str("kmat")) ? "material" : "unknown";
    snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"%s\" hash=0\n", (unsigned long long)asset_guid(rel), type);
    snprintf(path, sizeof path, "assets/%s.kmeta", rel);
    return put(root, path, meta, strlen(meta));
}

/* A text asset under assets/ and its sidecar (a fixed GUID). */
static bool put_asset(const char *root, const char *rel, const KlyStrBuf *sb) {
    char path[160];
    snprintf(path, sizeof path, "assets/%s", rel);
    return put_sb(root, path, sb) && put_meta(root, rel);
}

static void keys(KlyClip *c, const char *path, uint32_t index, const float *tv, uint32_t n) {
    KlyFCurve *f = &kly_clip_channel(c, path, index)->curve;
    for (uint32_t i = 0; i < n; ++i) kly_fcurve_insert(f, kly_keyframe(tv[2 * i], tv[2 * i + 1]));
}

/* greeter_idle: 2 s of breathing (the shoulder sways a little);
 * greeter_wave_small: a wave at half height, with an event at its peak. */
static void greeter_clips(KlyClip *idle, KlyClip *small) {
    kly_clip_init(idle, "greeter_idle");
    idle->guid = asset_guid("anim/greeter_idle.kanim");
    idle->start = 0, idle->end = 2, idle->flags = KLY_CLIP_LOOP;
    static const float sway[] = { 0, 0, 1, 0.08f, 2, 0 };
    keys(idle, "bone:Shoulder.euler", 2, sway, 3);
    kly_clip_finish(idle);
    kly_clip_init(small, "greeter_wave_small");
    small->guid = asset_guid("anim/greeter_wave_small.kanim");
    small->start = 0, small->end = 2, small->flags = KLY_CLIP_LOOP;
    static const float sh[] = { 0, 0, 1, 0.6f, 2, 0 };
    static const float fa[] = { 0, 0, 0.5f, 0.3f, 1, -0.2f, 1.5f, 0.3f, 2, 0 };
    keys(small, "bone:Shoulder.euler", 2, sh, 3);
    keys(small, "bone:Forearm.euler", 2, fa, 5);
    kly_clip_add_event(small, 1.0f, "wave_peak", NULL, 0.5f);
    kly_clip_finish(small);
}

static KlyGraphId gnode(KlyGraph *g, const char *type, float x, float y, const void *props) {
    KlyGraphId id = kly_graph_add_node(g, type, kly_v2(x, y));
    if (props) kly_graph_set_props(g, id, props);
    return id;
}

/* The greeter's animator: idle <-> wave on `near`; the wave a 1D tree on
 * `distance` (2 m: the full wave, 6 m: the small one). */
static bool greeter_graph(KlyStrBuf *out) {
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    const KlyGraphType *t = kly_anim_graph_type_register(reg);
    if (!t) return false;
    KlyGraph *g = kly_graph_create(t);
    uint64_t wave_clip = kly_anim_model_clip_id(asset_guid("kit/greeter.gltf"), 0);
    gnode(g, "anim.parameter", -400, -200, &(KlyAnimNodeParameter){ .name = "near", .type = "bool" });
    gnode(g, "anim.parameter", -400, -120, &(KlyAnimNodeParameter){ .name = "distance", .value = 10 });
    KlyGraphId layer = gnode(g, "anim.layer", -400, 0, &(KlyAnimNodeLayer){ .name = "Base", .weight = 1 });
    KlyGraphId idle = gnode(g, "anim.state", 0, -80, &(KlyAnimNodeState){ .name = "idle", .speed = 1, .is_default = true });
    KlyGraphId wave = gnode(g, "anim.state", 0, 120, &(KlyAnimNodeState){ .name = "wave", .speed = 1 });
    KlyGraphId c_idle = gnode(g, "anim.clip", -200, -80,
                              &(KlyAnimNodeClip){ .clip = asset_guid("anim/greeter_idle.kanim"), .loop = true, .speed = 1 });
    float th[2] = { 2.0f, 6.0f };
    KlyAnimNodeBlend1D tree = { .param = "distance" };
    tree.thresholds.data = th, tree.thresholds.len = tree.thresholds.cap = 2;
    KlyGraphId bt = gnode(g, "anim.blend1d", -200, 120, &tree);
    KlyGraphId c_wave = gnode(g, "anim.clip", -400, 100, &(KlyAnimNodeClip){ .clip = wave_clip, .loop = true, .speed = 1 });
    KlyGraphId c_small = gnode(g, "anim.clip", -400, 180,
                               &(KlyAnimNodeClip){ .clip = asset_guid("anim/greeter_wave_small.kanim"), .loop = true,
                                                   .speed = 1 });
    KlyGraphId t_in = gnode(g, "anim.transition", 200, 0,
                            &(KlyAnimNodeTransition){ .duration = 0.3f, .fixed_duration = true, .exit_time = 0.75f,
                                                      .conditions = "near" });
    KlyGraphId t_out = gnode(g, "anim.transition", 200, 60,
                             &(KlyAnimNodeTransition){ .duration = 0.4f, .fixed_duration = true, .has_exit_time = true,
                                                       .exit_time = 0.9f, .conditions = "!near" });
    bool ok = kly_graph_connect(g, layer, "states", idle, "parent", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, layer, "states", wave, "parent", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, c_idle, "motion", idle, "motion", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, bt, "motion", wave, "motion", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, c_wave, "motion", bt, "child0", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, c_small, "motion", bt, "child1", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, idle, "exit", t_in, "from", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, t_in, "to", wave, "enter", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, wave, "exit", t_out, "from", NULL) == KLY_GRAPH_CONNECTED &&
              kly_graph_connect(g, t_out, "to", idle, "enter", NULL) == KLY_GRAPH_CONNECTED;
    if (ok) kly_graph_save(g, out);
    else kly_log_error("example: the greeter's graph didn't connect");
    kly_graph_destroy(g);
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    return ok;
}

/* The intro (5 s): the dolly shot overrides the main camera and eases back
 * to the player's over its last 1.5 s; the dolly's path position runs
 * 0 -> 1 on a property track; the greeter waves over its animator. */
static void intro_timeline(KlyStrBuf *out) {
    KlyTimeline t;
    kly_timeline_init(&t, "intro");
    t.guid = asset_guid("cutscenes/intro.ktimeline");
    uint32_t cam = kly_timeline_add_track(&t, KLY_TRACK_CAMERA, "Shots");
    t.tracks.data[cam].role = kly_strdup("brain");
    kly_timeline_add_clip(&t, cam, &(KlyTimelineClip){ .name = "dolly", .start = 0, .duration = 5, .speed = 1,
                                                        .camera = INTRO_CAMERA_GUID, .ease_out = 1.5f,
                                                        .ease_out_curve = KLY_TL_EASE_SMOOTH });
    uint32_t dolly = kly_timeline_add_track(&t, KLY_TRACK_PROPERTY, "Dolly");
    t.tracks.data[dolly].guid = INTRO_CAMERA_GUID;
    KlyFCurve *pc = &kly_clip_channel(&t.tracks.data[dolly].curves, "KlyCamDolly.position", 0)->curve;
    kly_fcurve_insert(pc, kly_keyframe(0, 0));
    kly_fcurve_insert(pc, kly_keyframe(4, 1));
    kly_clip_finish(&t.tracks.data[dolly].curves);
    uint32_t an = kly_timeline_add_track(&t, KLY_TRACK_ANIMATION, "Greeter");
    t.tracks.data[an].role = kly_strdup("greeter");
    kly_timeline_add_clip(&t, an, &(KlyTimelineClip){ .name = "wave", .start = 0.5f, .duration = 3, .speed = 1,
                                                       .asset = kly_anim_model_clip_id(asset_guid("kit/greeter.gltf"), 0),
                                                       .ease_in = 0.3f, .ease_out = 0.3f, .ease_in_curve = KLY_TL_EASE_SMOOTH,
                                                       .ease_out_curve = KLY_TL_EASE_SMOOTH, .loop = true });
    uint32_t sg = kly_timeline_add_track(&t, KLY_TRACK_SIGNAL, "Story");
    kly_timeline_add_signal(&t, sg, 1.0f, "greet", "Welcome, Jac", 0, false);
    kly_timeline_add_signal(&t, sg, 5.0f, "intro_done", NULL, 0, true);
    t.duration = 5;
    kly_timeline_to_text(&t, out);
    kly_timeline_free(&t);
}

static const char intro_dolly_text[] =
    "kspline version=1 guid=%llu type=\"catmull_rom\" closed=#false {\n"
    "    point 21.0 2.6 22.0\n"
    "    point 19.0 2.2 19.5\n"
    "    point 16.8 1.9 17.2\n"
    "}\n";

static bool cine_assets(const char *root) {
    KlyClip idle, small;
    greeter_clips(&idle, &small);
    KlyStrBuf sb = { 0 };
    kly_clip_to_text(&idle, &sb);
    bool ok = put_asset(root, "anim/greeter_idle.kanim", &sb);
    kly_sb_clear(&sb);
    kly_clip_to_text(&small, &sb);
    ok = ok && put_asset(root, "anim/greeter_wave_small.kanim", &sb);
    kly_clip_free(&idle);
    kly_clip_free(&small);
    kly_sb_clear(&sb);
    ok = ok && greeter_graph(&sb) && put_asset(root, "anim/greeter.kgraph", &sb);
    kly_sb_clear(&sb);
    kly_sb_appendf(&sb, intro_dolly_text, (unsigned long long)asset_guid("anim/intro_dolly.kspline"));
    ok = ok && put_asset(root, "anim/intro_dolly.kspline", &sb);
    kly_sb_clear(&sb);
    intro_timeline(&sb);
    ok = ok && put_asset(root, "cutscenes/intro.ktimeline", &sb);
    kly_sb_free(&sb);
    return ok;
}

/* ---- shader-graph materials ---- */

typedef struct SgGen {
    KlyTypeRegistry *types;
    KlyGraphRegistry *reg;
    const KlyGraphType *type;
    bool ok;
} SgGen;

/* Sets one field of a node's props by name: numbers or a string. */
static void sgp(SgGen *s, KlyGraph *g, KlyGraphId node, const char *field, const float *v, uint32_t n, const char *str) {
    KlyGraphNode nd;
    if (!kly_graph_node(g, node, &nd) || !nd.props_type) {
        s->ok = false;
        return;
    }
    const KlyTypeDesc *td = kly_types_get(s->types, nd.props_type);
    const KlyFieldDesc *f = NULL;
    for (uint32_t i = 0; i < td->field_count; i++)
        if (strcmp(td->fields[i].name, field) == 0) f = &td->fields[i];
    if (!f) {
        kly_log_error("example: no field %s on %s", field, nd.type);
        s->ok = false;
        return;
    }
    uint8_t *buf = kly_alloc(td->size);
    kly_value_init(s->types, nd.props_type, buf, 1);
    kly_value_copy(s->types, nd.props_type, buf, nd.props, 1);
    uint8_t *p = buf + f->offset;
    const KlyTypeDesc *ft = kly_types_get(s->types, f->type);
    if (f->type == KLY_TYPE_STRING) {
        kly_free(*(char **)p);
        *(char **)p = kly_strdup(str);
    } else if (f->type == KLY_TYPE_BOOL) {
        *(bool *)p = v[0] != 0;
    } else if (f->type == KLY_TYPE_I32 || (ft && ft->kind == KLY_KIND_ENUM)) {
        *(int32_t *)p = (int32_t)v[0];
    } else {
        memcpy(p, v, sizeof(float) * n);
    }
    s->ok = kly_graph_set_props(g, node, buf) && s->ok;
    kly_value_fini(s->types, nd.props_type, buf, 1);
    kly_free(buf);
}

static void sgf(SgGen *s, KlyGraph *g, KlyGraphId n, const char *field, float a) { sgp(s, g, n, field, &a, 1, NULL); }
static void sgv(SgGen *s, KlyGraph *g, KlyGraphId n, const char *field, float a, float b, float c, float d) {
    float v[4] = { a, b, c, d };
    sgp(s, g, n, field, v, 4, NULL);
}
static void sgs(SgGen *s, KlyGraph *g, KlyGraphId n, const char *field, const char *str) { sgp(s, g, n, field, NULL, 0, str); }
static KlyGraphId sgn(SgGen *s, KlyGraph *g, const char *type, float x, float y) {
    KlyGraphId id = kly_graph_add_node(g, type, kly_v2(x, y));
    s->ok = s->ok && id;
    return id;
}
static void sgl(SgGen *s, KlyGraph *g, KlyGraphId a, const char *ap, KlyGraphId b, const char *bp) {
    KlyGraphConnectResult r = kly_graph_connect(g, a, ap, b, bp, NULL);
    if (r != KLY_GRAPH_CONNECTED && r != KLY_GRAPH_CONNECTED_CONVERTED) {
        kly_log_error("example: shader graph link %s -> %s failed", ap, bp);
        s->ok = false;
    }
}

/* The Meadow's pond: transparent water. Deep and shallow colours mixed by
 * a fresnel, two gradient noises scrolling in opposite directions bend the
 * normal, and waves move the surface (world space, so the surface mesh's
 * flat scale doesn't flatten them). */
static void pond_graph(SgGen *s, KlyStrBuf *out) {
    KlyGraph *g = kly_graph_create(s->type);
    KlyGraphId o = sgn(s, g, "output.pbr", 1000, 0);
    sgf(s, g, o, "blend", 2); /* transparent */
    sgf(s, g, o, "offset_space", 1);
    KlyGraphId deep = sgn(s, g, "param.color", 0, 0);
    sgs(s, g, deep, "name", "deep_color");
    sgs(s, g, deep, "group", "Water");
    sgv(s, g, deep, "value", 0.02f, 0.10f, 0.14f, 1);
    KlyGraphId shallow = sgn(s, g, "param.color", 0, 120);
    sgs(s, g, shallow, "name", "shallow_color");
    sgs(s, g, shallow, "group", "Water");
    sgv(s, g, shallow, "value", 0.12f, 0.42f, 0.46f, 1);
    KlyGraphId fres = sgn(s, g, "util.fresnel", 200, 60);
    sgf(s, g, fres, "power", 3);
    KlyGraphId mix = sgn(s, g, "math.lerp", 400, 40);
    sgl(s, g, deep, "out", mix, "a");
    sgl(s, g, shallow, "out", mix, "b");
    sgl(s, g, fres, "out", mix, "t");
    sgl(s, g, mix, "out", o, "base_color");
    KlyGraphId alpha = sgn(s, g, "math.remap", 400, 160);
    sgl(s, g, fres, "out", alpha, "in");
    sgv(s, g, alpha, "out_min", 0.7f, 0.7f, 0.7f, 0.7f);
    sgv(s, g, alpha, "out_max", 0.95f, 0.95f, 0.95f, 0.95f);
    sgl(s, g, alpha, "out", o, "alpha");
    sgf(s, g, o, "roughness", 0.06f);
    /* ripples */
    KlyGraphId time = sgn(s, g, "input.time", 0, 300);
    KlyGraphId speed = sgn(s, g, "param.float", 0, 400);
    sgs(s, g, speed, "name", "wave_speed");
    sgs(s, g, speed, "group", "Waves");
    sgf(s, g, speed, "value", 0.4f);
    sgf(s, g, speed, "max", 4);
    KlyGraphId t = sgn(s, g, "math.multiply", 200, 340);
    sgl(s, g, time, "time", t, "a");
    sgl(s, g, speed, "out", t, "b");
    KlyGraphId pos = sgn(s, g, "input.position", 0, 520); /* world */
    KlyGraphId xz = sgn(s, g, "math.swizzle", 200, 520);
    sgs(s, g, xz, "mask", "xz");
    sgl(s, g, pos, "position", xz, "in");
    KlyGraphId a1 = sgn(s, g, "math.add", 400, 420), a2 = sgn(s, g, "math.subtract", 400, 520);
    sgl(s, g, xz, "out", a1, "a");
    sgl(s, g, t, "out", a1, "b");
    sgl(s, g, xz, "out", a2, "a");
    sgl(s, g, t, "out", a2, "b");
    KlyGraphId n1 = sgn(s, g, "noise.gradient", 600, 420), n2 = sgn(s, g, "noise.gradient", 600, 520);
    sgf(s, g, n1, "scale", 1.3f);
    sgf(s, g, n2, "scale", 2.1f);
    sgl(s, g, a1, "out", n1, "uv");
    sgl(s, g, a2, "out", n2, "uv");
    KlyGraphId nx = sgn(s, g, "math.subtract", 750, 440), ny = sgn(s, g, "math.subtract", 750, 520);
    sgl(s, g, n1, "out", nx, "a");
    sgl(s, g, n2, "out", nx, "b");
    sgl(s, g, n2, "out", ny, "a");
    sgv(s, g, ny, "b", 0.5f, 0.5f, 0.5f, 0.5f);
    KlyGraphId nrm = sgn(s, g, "math.combine", 880, 460);
    sgl(s, g, nx, "out", nrm, "x");
    sgl(s, g, ny, "out", nrm, "y");
    sgf(s, g, nrm, "z", 1.5f);
    sgl(s, g, nrm, "xyz", o, "normal");
    /* waves: up and down along x and z */
    KlyGraphId sx = sgn(s, g, "math.split", 200, 700);
    sgl(s, g, pos, "position", sx, "in");
    KlyGraphId ph = sgn(s, g, "math.add", 400, 700);
    sgl(s, g, sx, "x", ph, "a");
    sgl(s, g, sx, "z", ph, "b");
    KlyGraphId ph2 = sgn(s, g, "math.add", 500, 700);
    sgl(s, g, ph, "out", ph2, "a");
    sgl(s, g, time, "time", ph2, "b");
    KlyGraphId wave = sgn(s, g, "math.sin", 600, 700);
    sgl(s, g, ph2, "out", wave, "in");
    KlyGraphId height = sgn(s, g, "param.float", 600, 800);
    sgs(s, g, height, "name", "wave_height");
    sgs(s, g, height, "group", "Waves");
    sgf(s, g, height, "value", 0.02f);
    sgf(s, g, height, "max", 0.2f);
    KlyGraphId h = sgn(s, g, "math.multiply", 750, 700);
    sgl(s, g, wave, "out", h, "a");
    sgl(s, g, height, "out", h, "b");
    KlyGraphId off = sgn(s, g, "math.combine", 880, 700);
    sgl(s, g, h, "out", off, "y");
    sgf(s, g, off, "w", 0);
    sgl(s, g, off, "xyz", o, "vertex_offset");
    if (s->ok) kly_graph_save(g, out);
    kly_graph_destroy(g);
}

/* The portal frames: dark stone with a glow that pulses (the "pulse"
 * subgraph: sin(t rate) remapped to 0.4 .. 1) in bands scrolling up the
 * frame (a custom Slang node). */
static void portal_graph(SgGen *s, KlyStrBuf *out) {
    KlyGraph *g = kly_graph_create(s->type);
    KlyGraphId sid = kly_graph_add_subgraph(g, "pulse");
    KlyGraph *sg = kly_graph_subgraph(g, sid);
    KlyGraphId in_t = sgn(s, sg, KLY_GRAPH_NODE_INPUT, 0, 0), in_r = sgn(s, sg, KLY_GRAPH_NODE_INPUT, 0, 100);
    s->ok = s->ok && kly_graph_set_props(sg, in_t, &(KlyGraphPort){ "t", "float" }) &&
            kly_graph_set_props(sg, in_r, &(KlyGraphPort){ "rate", "float" });
    KlyGraphId mul = sgn(s, sg, "math.multiply", 200, 0), sn = sgn(s, sg, "math.sin", 320, 0), rm = sgn(s, sg, "math.remap", 440, 0);
    sgl(s, sg, in_t, "value", mul, "a");
    sgl(s, sg, in_r, "value", mul, "b");
    sgl(s, sg, mul, "out", sn, "in");
    sgl(s, sg, sn, "out", rm, "in");
    sgv(s, sg, rm, "in_min", -1, -1, -1, -1);
    sgv(s, sg, rm, "out_min", 0.4f, 0.4f, 0.4f, 0.4f);
    KlyGraphId pout = sgn(s, sg, KLY_GRAPH_NODE_OUTPUT, 600, 0);
    s->ok = s->ok && kly_graph_set_props(sg, pout, &(KlyGraphPort){ "value", "float" });
    sgl(s, sg, rm, "out", pout, "value");
    KlyGraphId o = sgn(s, g, "output.pbr", 900, 0);
    sgv(s, g, o, "base_color", 0.16f, 0.15f, 0.2f, 1);
    sgf(s, g, o, "roughness", 0.8f);
    KlyGraphId glow = sgn(s, g, "param.color", 0, 0);
    sgs(s, g, glow, "name", "glow");
    sgv(s, g, glow, "value", 0.5f, 0.9f, 3.0f, 1);
    KlyGraphId rate = sgn(s, g, "param.float", 0, 300);
    sgs(s, g, rate, "name", "pulse_rate");
    sgf(s, g, rate, "value", 2.0f);
    sgf(s, g, rate, "max", 10);
    KlyGraphId time = sgn(s, g, "input.time", 0, 200);
    KlyGraphId inst = sgn(s, g, KLY_GRAPH_NODE_SUBGRAPH, 200, 220);
    s->ok = s->ok && kly_graph_set_props(g, inst, &(KlyGraphSubgraphRef){ sid });
    sgl(s, g, time, "time", inst, "t");
    sgl(s, g, rate, "out", inst, "rate");
    KlyGraphId bands = sgn(s, g, "custom.slang", 200, 400);
    sgs(s, g, bands, "inputs", "float3 pos, float t");
    sgs(s, g, bands, "outputs", "float bands");
    sgs(s, g, bands, "code", "// bright bands climbing the frame (object-space height, metres)\n"
                             "float f = frac(pos.y * 1.2 - t * 0.5);\n"
                             "bands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));");
    KlyGraphId pos = sgn(s, g, "input.position", 0, 420);
    sgf(s, g, pos, "space", 0); /* object */
    sgl(s, g, pos, "position", bands, "pos");
    sgl(s, g, time, "time", bands, "t");
    KlyGraphId k = sgn(s, g, "math.multiply", 450, 300);
    sgl(s, g, inst, "value", k, "a");
    sgl(s, g, bands, "bands", k, "b");
    KlyGraphId e = sgn(s, g, "math.multiply", 650, 100);
    sgl(s, g, glow, "out", e, "a");
    sgl(s, g, k, "out", e, "b");
    sgl(s, g, e, "out", o, "emissive");
    if (s->ok) kly_graph_save(g, out);
    kly_graph_destroy(g);
}

static bool put_material(const char *root, const char *rel, const char *graph, const char *name, const float *v, uint32_t n) {
    KlyMaterialFile m;
    kly_material_file_init(&m);
    m.shader = asset_guid(graph);
    kly_material_file_set(&m, name, v, n);
    KlyStrBuf sb = { 0 };
    kly_material_file_write(&m, &sb);
    bool ok = put_asset(root, rel, &sb);
    kly_sb_free(&sb);
    kly_material_file_free(&m);
    return ok;
}

static bool material_assets(const char *root) {
    SgGen s = { .types = kly_types_create(), .ok = true };
    s.reg = kly_graph_registry_create(s.types);
    s.type = kly_shader_graph_register(s.reg);
    s.ok = s.type != NULL;
    KlyStrBuf sb = { 0 };
    if (s.ok) pond_graph(&s, &sb);
    bool ok = s.ok && put_asset(root, "materials/pond_water.kgraph", &sb);
    kly_sb_clear(&sb);
    if (ok) portal_graph(&s, &sb);
    ok = ok && s.ok && put_asset(root, "materials/portal_glow.kgraph", &sb);
    kly_sb_free(&sb);
    kly_graph_registry_destroy(s.reg);
    kly_types_destroy(s.types);
    ok = ok && put_material(root, "materials/pond_water.kmat", "materials/pond_water.kgraph", "wave_height", (float[]){ 0.025f }, 1);
    ok = ok && put_material(root, "materials/portal_glow.kmat", "materials/portal_glow.kgraph", "glow",
                            (float[]){ 0.6f, 0.95f, 2.6f, 1.0f }, 4);
    if (!ok) kly_log_error("example: shader-graph materials failed");
    return ok;
}

/* The cameras and the intro's director, in the Entrance Hall. The main
 * camera and the player's camera are global (they leave the hall with Jac:
 * through the portal, after a world shift); the intro's are the hall's. */
static void cine_entities(KlyStrBuf *sb) {
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"main_camera\"\n"
                   "    KlyTransform { pos 17.4 1.95 21.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyCamera fov_deg=60.0 near_m=0.1 far_m=4000.0\n"
                   "    KlyCameraBrain default_style=2 default_time=1.0\n"
                   "    KlyDynamic\n"
                   "    KlyPortalTraveller\n"
                   "    SaveProfile kind=\"Global\"\n"
                   "}\n",
                   (unsigned long long)MAIN_CAMERA_GUID);
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"player_camera\"\n"
                   "    KlyTransform { pos 17.4 1.95 21.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyVirtualCamera priority=10 follow=%llu fov_deg=60.0\n"
                   "    KlyCamThirdPerson arm=0.25 distance=4.0 collide=#true radius=0.25 damping_out=0.6 input_x=\"look_x\" "
                   "speed_x=120.0 {\n"
                   "        shoulder 0.4 1.5 0.0\n"
                   "        damping 0.1 0.25 0.1\n"
                   "    }\n"
                   "    KlyDynamic\n"
                   "    KlyPortalTraveller\n"
                   "    SaveProfile kind=\"Global\"\n"
                   "}\n",
                   (unsigned long long)PLAYER_CAMERA_GUID, (unsigned long long)JAC_GUID);
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"intro_camera\"\n"
                   "    KlyTransform { pos 21.0 2.6 22.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyVirtualCamera enabled=#false look_at=%llu fov_deg=50.0\n"
                   "    KlyCamDolly path=%llu\n"
                   "    KlyCamHardLookAt\n"
                   "}\n",
                   (unsigned long long)INTRO_CAMERA_GUID, (unsigned long long)GREETER_GUID,
                   (unsigned long long)asset_guid("anim/intro_dolly.kspline"));
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"intro\"\n"
                   "    KlyDirector timeline=%llu playing=#true wrap=0 {\n"
                   "        bindings { - role=\"greeter\" guid=%llu; - role=\"brain\" guid=%llu; }\n"
                   "    }\n"
                   "    SaveProfile kind=\"ZoneLocal\"\n"
                   "}\n",
                   (unsigned long long)INTRO_DIRECTOR_GUID, (unsigned long long)asset_guid("cutscenes/intro.ktimeline"),
                   (unsigned long long)GREETER_GUID, (unsigned long long)MAIN_CAMERA_GUID);
}


/* Entities of the story that belong to a zone of Main or Outdoors (the
 * portals and the death trigger), appended to the zone's file. */
static void story_entities(KlyWorld *w, KlyZoneKey key, KlyStrBuf *sb) {
    const char *wk = kly_world_key(w);
    KlyIVec3 a = kly_world_zone_anchor(w, key);
    if (a.x != 0 || a.y != 0 || a.z != 0) return;
    uint64_t portal = asset_guid("kit/portal.gltf");
    if (strcmp(wk, "Main") == 0 || strcmp(wk, "Outdoors") == 0) {
        bool hall = strcmp(wk, "Main") == 0;
        /* A portal facing +Z: walk into its front (towards -Z) to go through.
         * Its frame collides (a mesh collider of the asset without the face). */
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"%s\"\n"
                       "    KlyTransform { pos %s; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                       "    KlyPortal mesh=%llu face=0\n"
                       "    KlyStaticMesh asset=%llu mesh=0 material=%llu\n"
                       "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                       "    KlyCollider type=5 asset=%llu\n"
                       "}\n",
                       (unsigned long long)(hall ? PORTAL_HALL_GUID : PORTAL_MEADOW_GUID),
                       hall ? "portal_to_meadow" : "portal_to_hall", hall ? "10.0 0.2 20.0" : "32.0 0.0 40.0",
                       (unsigned long long)portal, (unsigned long long)portal,
                       (unsigned long long)asset_guid("materials/portal_glow.kmat"), (unsigned long long)portal);
    }
    if (strcmp(wk, "Outdoors") == 0) {
        /* The pond past the Meadow's portal: walking into it kills Jac, who
         * wakes in the Spirit world's Entrance Hall. */
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"death_by_the_pond\"\n"
                       "    KlyTransform { pos 32.0 0.0 52.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                       "    JacDeathZone respawn_zone=%llu effect=%llu duration=1.5 {\n"
                       "        half_extents 3.0 2.0 3.0\n"
                       "        respawn_pos 17.0 0.2 17.0\n"
                       "    }\n"
                       "}\n",
                       (unsigned long long)DEATH_ZONE_GUID, (unsigned long long)kly_zone_key("Spirit", kly_iv3(0, 0, 0)),
                       (unsigned long long)asset_guid("fx/shift_death.kfx"));
        /* its water: the pond kit piece flattened into a 6 x 6 m surface
         * just above the ground, drawn with the pond_water material */
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"pond_water\"\n"
                       "    KlyTransform { pos 32.0 0.06 52.0; rot 0.0 0.0 0.0 1.0; scale 1.5 0.1 1.5; }\n"
                       "    KlyStaticMesh asset=%llu mesh=0 material=%llu\n"
                       "}\n",
                       (unsigned long long)POND_WATER_GUID, (unsigned long long)asset_guid("kit/pond.gltf"),
                       (unsigned long long)asset_guid("materials/pond_water.kmat"));
    }
}

typedef struct DoorCtx {
    const KlyTileset *ts;
    KlyWorld *w;
    KlyZoneKey zone;
    int32_t per[3];
    KlyStrBuf *sb;
    uint32_t *next;
} DoorCtx;

static void door_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    DoorCtx *d = user;
    if (layer != KLY_TILE_LAYER_OPENING || c.tile != (uint16_t)kly_tileset_find_tile(d->ts, "door")) return;
    KlyDVec3 o = kly_world_cell_origin(d->w, kly_world_zone_anchor(d->w, d->zone));
    const double *g = d->ts->grid;
    /* the door kit is 1 x 2.6 x 0.1 m on the cell's floor; turn it like the tile */
    uint32_t rot = c.xform & KLY_XFORM_ROT_MASK;
    char q[64], pos[96];
    /* quarter turns about +Y: (0, sin(r * 45 deg), 0, cos(r * 45 deg)) */
    double sy = rot == 0 ? 0.0 : rot == 1 ? 0.70710678118654752 : rot == 2 ? 1.0 : 0.70710678118654752;
    double cw = rot == 0 ? 1.0 : rot == 1 ? 0.70710678118654752 : rot == 2 ? 0.0 : -0.70710678118654752;
    snprintf(q, sizeof q, "0.0 %.8f 0.0 %.8f", sy, cw);
    snprintf(pos, sizeof pos, "%.2f %.2f %.2f", (x + 0.5) * g[0] - o.x, y * g[1] - o.y + 0.2 + 1.3, (z + 0.5) * g[2] - o.z);
    kly_sb_appendf(d->sb,
                   "entity %llu {\n"
                   "    KlyName name=\"door\"\n"
                   "    KlyTransform { pos %s; rot %s; scale 1.0 1.0 1.0; }\n"
                   "    KlyRigidBody motion=1 friction=0.5 gravity_factor=1.0\n"
                   "    KlyCollider type=1 { half_extents 0.5 1.3 0.1; }\n"
                   "    JacDoor radius=3.0 open_height=2.7 speed=2.0\n"
                   "    SaveProfile kind=\"ZoneLocal\"\n"
                   "}\n",
                   (unsigned long long)(DOOR_GUID_BASE + (*d->next)++), pos, q);
}

/* One gameplay door (JacDoor, a kinematic box) per door tile the zone owns:
 * door tiles are on the Opening layer, which gets no static collider. */
static void door_entities(const KlyTileGrid *g, const KlyTileset *ts, KlyWorld *w, KlyZoneKey zone,
                          const int32_t per[3], uint32_t *next, KlyStrBuf *sb) {
    KlyIVec3 a = kly_world_zone_anchor(w, zone);
    DoorCtx d = { ts, w, zone, { per[0], per[1], per[2] }, sb, next };
    kly_tile_grid_visit(g, kly_cell_box(a.x * per[0], a.y * per[1], a.z * per[2], (a.x + 1) * per[0],
                                        (a.y + 1) * per[1], (a.z + 1) * per[2]), door_tile, &d);
}

/* Writes a zone file: hand-written entities, then the zone's tiles. */
static bool write_zone(const char *root, KlyWorld *w, KlyZoneKey key, const char *entities, const KlyTileGrid *g,
                       const KlyTileset *ts, const int32_t per[3]) {
    KlyIVec3 a = kly_world_zone_anchor(w, key);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(a, id, sizeof id);
    KlyStrBuf text = { 0 };
    kly_sb_appendf(&text, "zone \"%s\" world=\"%s\"\n%s", id, kly_world_key(w), entities);
    story_entities(w, key, &text);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *sec = kly_kdl_add(&doc, NULL, "section");
    kly_kdl_arg(&doc, sec, kly_kdl_str(&doc, "tiles"));
    ZoneOwner o = { w, { per[0], per[1], per[2] } };
    KlyTileSection s = { kly_cell_box(a.x * per[0], a.y * per[1], a.z * per[2], (a.x + 1) * per[0], (a.y + 1) * per[1],
                                      (a.z + 1) * per[2]),
                         owner, &o, key };
    kly_tile_section_write_kdl(g, ts, &s, &doc, sec);
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    KlyStrBuf path = { 0 };
    kly_project_zone_path(w, a, "", &path);
    bool ok = put_sb(root, kly_sb_cstr(&path) + (kly_sb_cstr(&path)[0] == '/'), &text);
    kly_sb_free(&path);
    kly_sb_free(&text);
    return ok;
}

/* The lighting environment of a world (its .kworld's environment node,
 * KlyEnvironmentDesc in kly/render.h): the sky, sun and clouds, the
 * painterly grade. Both worlds share the afternoon: the Meadow lit from
 * behind its portal's camera, the hall's windows by the same sun. */
static void world_sky(KlyWorld *w, bool outside) {
    KlyEnvironmentDesc e;
    kly_environment_default(&e);
    e.sky.time_of_day = 16.0f;
    e.sky.sun_azimuth = 20.0f;
    e.sky.sun_elevation = 55.0f;
    e.sky.turbidity = 2.8f;
    e.sky.cloud_coverage = 0.32f;
    e.sky.cloud_scale = 0.75f;
    e.sky.cloud_speed = 6.0f;
    e.sky.ground_albedo = outside ? kly_v3(0.16f, 0.21f, 0.1f) : kly_v3(0.22f, 0.2f, 0.17f);
    e.exposure = outside ? 1.45f : 1.25f; /* a high key: the bright sky would meter the scene down */
    if (outside) { /* a light haze over the hills */
        e.fog = (KlyRenderFog){ .density = 0.002f, .height_falloff = 0.05f, .base_height = 0.0f, .anisotropy = 0.6f,
                                .distance = 160.0f };
    }
    kly_environment_write(&e, kly_world_extras(w), NULL);
}

/* Warm lamps of the Entrance Hall (KlyLight): two by the walls, one over
 * the middle that casts shadows. */
static void hall_lamps(KlyStrBuf *sb) {
    static const struct { float x, y, z, intensity, range; bool shadows; } lamps[] = {
        { 9.0f, 3.2f, 9.0f, 12.0f, 12.0f, false },
        { 25.0f, 3.2f, 9.0f, 12.0f, 12.0f, false },
        { 17.0f, 4.2f, 24.0f, 22.0f, 16.0f, true },
    };
    for (uint32_t i = 0; i < sizeof lamps / sizeof lamps[0]; ++i)
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"hall_lamp_%u\"\n"
                       "    KlyTransform { pos %.1f %.1f %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                       "    KlyLight type=0 intensity=%.1f range=%.1f shadows=%s { color 1.0 0.7 0.42; }\n"
                       "}\n",
                       (unsigned long long)(HALL_LAMP_GUID + i), i, (double)lamps[i].x, (double)lamps[i].y, (double)lamps[i].z,
                       (double)lamps[i].intensity, (double)lamps[i].range, lamps[i].shadows ? "#true" : "#false");
}

/* A static slab under a zone so dynamic props have something to land on. */
static void ground_entity(KlyStrBuf *sb, uint64_t guid, float hx, float y, float hz) {
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyTransform { pos %.1f %.2f %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyRigidBody motion=0 friction=0.6 gravity_factor=1.0 allow_sleeping=#true\n"
                   "    KlyCollider type=1 { half_extents %.1f 0.5 %.1f; }\n"
                   "}\n",
                   (unsigned long long)guid, (double)hx, (double)(y - 0.5f), (double)hz, (double)hx, (double)hz);
}

/* The greeter by the hall's west wall (its animator waves when Jac comes
 * near), and an animated door (its
 * frame is a static mesh, batched; the swinging panel is skinned rigidly to
 * its node). Ids of imported skeletons, meshes and clips derive from the
 * model's GUID (kly/anim.h). */
static void animated_entities(KlyStrBuf *sb) {
    uint64_t greeter = asset_guid("kit/greeter.gltf"), door = asset_guid("kit/swing_door.gltf");
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"greeter\"\n"
                   "    KlyTransform { pos 14.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyAnimRig skeleton=%llu setup=0\n"
                   "    KlyAnimator graph=%llu speed=1.0 playing=#true\n"
                   "    KlySkinnedMesh mesh=%llu rig=0 dual_quaternion=#false\n"
                   "    JacGreeter radius=4.0\n"
                   "}\n",
                   (unsigned long long)GREETER_GUID, (unsigned long long)kly_anim_model_skeleton_id(greeter),
                   (unsigned long long)asset_guid("anim/greeter.kgraph"), (unsigned long long)kly_anim_mesh_id(greeter, 0));
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"swing_door\"\n"
                   "    KlyTransform { pos 6.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyAnimRig skeleton=%llu setup=0\n"
                   "    KlyAnimPlayer clip=%llu time=0.0 speed=0.5 playing=#true loop=#true\n"
                   "    KlySkinnedMesh mesh=%llu rig=0 dual_quaternion=#false\n"
                   "}\n"
                   "entity %llu {\n"
                   "    KlyName name=\"swing_door_frame\"\n"
                   "    KlyTransform { pos 6.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyStaticMesh asset=%llu mesh=0\n"
                   "}\n",
                   (unsigned long long)SWING_DOOR_GUID, (unsigned long long)kly_anim_model_skeleton_id(door),
                   (unsigned long long)kly_anim_model_clip_id(door, 0), (unsigned long long)kly_anim_mesh_id(door, 1),
                   (unsigned long long)(SWING_DOOR_GUID + 1), (unsigned long long)door);
}

static bool interior(const char *root, KlyProject *p) {
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .display_name = "Main",
                                                              .cell_size = { 32, 16, 32 }, .overlap_m = 4, .seed = 1 });
    const char *names[] = { "Entrance Hall", "Gallery", "Library" };
    KlyZoneKey keys[3];
    for (int i = 0; i < 3; ++i) {
        KlyIVec3 c = kly_iv3(i, 0, 0);
        /* Step 2 creates the zone; step 3 renames it (the ID never changes). */
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &keys[i]));
        kly_world_zone_set_display_name(w, keys[i], names[i]);
    }
    kly_project_set_start_zone(p, keys[0]);
    kly_kdl_add(kly_world_extras(w), NULL, "tileset");
    kly_kdl_arg(kly_world_extras(w), kly_world_extras(w)->root.last_child, kly_kdl_str(kly_world_extras(w), "interior"));
    world_sky(w, false);

    KlyTileset ts;
    if (!interior_tileset(&ts)) return false;
    KlyStrBuf tsb = { 0 };
    kly_tileset_write(&ts, &tsb);
    bool ok = put_sb(root, "tilesets/interior.ktiles", &tsb);
    kly_sb_free(&tsb);
    /* Steps 5 and 6: rooms painted with the Room tool; the solver fills
     * walls, floors, ceilings and the doors that join them. 16 x 4 x 16
     * tiles per cell. */
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    kly_tile_room_add(b, kly_cell_box(2, 0, 2, 15, 3, 14), NULL);  /* Entrance Hall */
    kly_tile_room_add(b, kly_cell_box(14, 0, 3, 31, 3, 13), NULL); /* Gallery, through the hall's east wall */
    kly_tile_room_add(b, kly_cell_box(30, 0, 2, 46, 3, 14), NULL); /* Library */
    ok = ok && kly_tile_build_solve(b, NULL);
    ok = ok && kly_tile_room_doors(b, NULL) >= 2 && kly_tile_room_unreachable(b) == 0;
    if (!ok) kly_log_error("example: the rooms did not solve");
    int32_t per[3] = { 16, 4, 16 };
    uint32_t doors = 0;
    for (int i = 0; i < 3 && ok; ++i) {
        KlyStrBuf e = { 0 };
        ground_entity(&e, 0x4a41430000000100ull + (uint64_t)i, 16.0f, 0.2f, 16.0f);
        if (i == 0) {
            kly_sb_append_c(&e, "entity 5352135737868780033 {\n"
                                "    KlyName name=\"player_start\"\n"
                                "    KlyTransform { pos 17.0 0.2 17.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                                "}\n");
            /* a crate Jac can push: saved as zone-local deltas */
            kly_sb_appendf(&e,
                           "entity 5352135737868780034 {\n"
                           "    KlyTransform { pos 10.0 0.7 10.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                           "    KlyRigidBody motion=2 friction=0.5 linear_damping=0.05 angular_damping=0.05 "
                           "gravity_factor=1.0 allow_sleeping=#true\n"
                           "    KlyCollider type=1 { half_extents 0.5 0.5 0.5; }\n"
                           "    KlyStaticMesh asset=%llu mesh=0\n"
                           "    SaveProfile kind=\"ZoneLocal\"\n"
                           "}\n",
                           (unsigned long long)asset_guid("kit/crate.gltf"));
        }
        if (i == 0) animated_entities(&e), cine_entities(&e), hall_lamps(&e);
        door_entities(g, &ts, w, keys[i], per, &doors, &e);
        ok = write_zone(root, w, keys[i], kly_sb_cstr(&e), g, &ts, per);
        kly_sb_free(&e);
    }
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
    return ok;
}

/* ---- Outdoors terrain ---- */

static KlyTerrainLayer layer(const char *name, float r, float g, float b, float detail, KlyTerrainStyle style) {
    KlyTerrainLayer l = { .color = { r, g, b, 1.0f }, .detail = detail, .style = (uint32_t)style };
    snprintf(l.name, sizeof l.name, "%s", name);
    return l;
}

static KlyFoliageType foliage(const char *name, KlyFoliageShape shape, uint32_t layer_index, float density, float max_slope,
                              float min_height, float size, float r, float g, float b, bool hlod) {
    KlyFoliageType f = { .layer = layer_index, .density = density, .max_slope_deg = max_slope, .min_height = min_height,
                         .max_height = 96.0f, .min_scale = 0.75f, .max_scale = 1.3f, .size = size, .shape = (uint32_t)shape,
                         .color = { r, g, b, 1.0f }, .hlod = hlod };
    snprintf(f.name, sizeof f.name, "%s", name);
    return f;
}

static KlyTerrainSettings outdoor_settings(void) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 65; /* 1 m samples over 64 m cells */
    s.height_min = -32.0f;
    s.height_max = 96.0f;
    s.layer_count = 4;
    /* painterly styles tinted by the colours (kly/procgen.h) */
    s.layers[0] = layer("grass", 0.22f, 0.40f, 0.11f, 0.35f, KLY_TERRAIN_STYLE_GRASS);
    s.layers[1] = layer("dirt", 0.40f, 0.30f, 0.18f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    s.layers[2] = layer("rock", 0.45f, 0.44f, 0.42f, 0.50f, KLY_TERRAIN_STYLE_ROCK);
    s.layers[3] = layer("meadow", 0.36f, 0.47f, 0.15f, 0.40f, KLY_TERRAIN_STYLE_GRASS);
    /* the built-in procedural plants: grass clumps, flowers, bushes,
     * pines on the hills, a few broadleaf trees, boulders on the rock */
    s.foliage_count = 8;
    s.foliage[0] = foliage("tuft", KLY_FOLIAGE_GRASS, 0, 0.18f, 30, -32, 0.55f, 0.27f, 0.50f, 0.13f, false);
    s.foliage[1] = foliage("flower", KLY_FOLIAGE_FLOWER, 3, 0.08f, 25, -32, 0.5f, 0.95f, 0.78f, 0.22f, false);
    s.foliage[2] = foliage("bush", KLY_FOLIAGE_BUSH, 0, 0.002f, 25, -32, 1.3f, 0.20f, 0.40f, 0.13f, true);
    s.foliage[3] = foliage("pine", KLY_FOLIAGE_PINE, 0, 0.0015f, 35, 5, 9.0f, 0.10f, 0.26f, 0.13f, true);
    s.foliage[4] = foliage("boulder", KLY_FOLIAGE_ROCK, 2, 0.004f, 60, -32, 1.2f, 0.52f, 0.50f, 0.47f, true);
    s.foliage[5] = foliage("oak", KLY_FOLIAGE_TREE, 0, 0.0007f, 25, 2, 8.0f, 0.22f, 0.42f, 0.12f, true);
    s.foliage[6] = foliage("meadow grass", KLY_FOLIAGE_GRASS, 3, 0.25f, 25, -32, 0.45f, 0.36f, 0.54f, 0.14f, false);
    s.foliage[7] = foliage("bluebell", KLY_FOLIAGE_FLOWER, 3, 0.02f, 25, -32, 0.4f, 0.45f, 0.48f, 0.95f, false);
    return s;
}

static double smooth01(double e0, double e1, double x) {
    double u = (x - e0) / (e1 - e0);
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3 - 2 * u);
}

/* A flat meadow (centred on the "Meadow" zone) in a bowl of rolling hills,
 * a dirt path out of it, rock on the steep slopes. Only brushes, seeded
 * noise and plain arithmetic: the same bytes on every platform. */
static void outdoor_shape(KlyTerrain *t) {
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 0.0);
    /* the bowl: 1 m samples over x, z in [-64, 128] */
    for (int64_t gz = -64; gz <= 128; ++gz)
        for (int64_t gx = -64; gx <= 128; ++gx) {
            double dx = (double)gx - 32.0, dz = (double)gz - 32.0, r = sqrt(dx * dx + dz * dz);
            kly_terrain_set_height(t, gx, gz, 16.0 * smooth01(24.0, 92.0, r));
        }
    /* rolling hills, stronger away from the meadow */
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 5; ++j) {
            double cx = -48.0 + 44.0 * i, cz = -48.0 + 44.0 * j;
            double dx = cx - 32.0, dz = cz - 32.0;
            if (dx * dx + dz * dz < 40.0 * 40.0) continue;
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_NOISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 40,
                                                     .strength = 1, .hardness = 0.3f, .seed = 8, .noise_scale = 22 },
                              cx, cz, NULL);
        }
    /* the meadow stays level, then everything is softened */
    for (int i = 0; i < 4; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_FLATTEN, .falloff = KLY_FALLOFF_SMOOTH, .radius = 26,
                                                 .strength = 0.8f, .hardness = 0.5f, .target_height = 0.0f },
                          32, 32, NULL);
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 5; ++j)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_SMOOTH, .falloff = KLY_FALLOFF_LINEAR, .radius = 30,
                                                     .strength = 0.6f },
                              -48.0 + 44.0 * i, -48.0 + 44.0 * j, NULL);
    /* level ground at y = 0 from the meadow past the portal (z = 40) to the
     * pond's death trigger (z = 52), so both stand on the surface */
    for (int i = 0; i < 3; ++i)
        for (double z = 28; z <= 64; z += 2)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_FLATTEN, .falloff = KLY_FALLOFF_SMOOTH, .radius = 10,
                                                     .strength = 1, .hardness = 0.6f, .target_height = 0.0f },
                              32, z, NULL);
    /* the pond's muddy bank around the trigger */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 5,
                                             .strength = 1, .hardness = 0.5f, .layer = 1 },
                      32, 52, NULL);
    /* splat: meadow flowers in the middle, a dirt path east and north */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 18,
                                             .strength = 0.85f, .hardness = 0.4f, .layer = 3 },
                      32, 32, NULL);
    static const double path[][2] = { { 32, 32 }, { 56, 40 }, { 84, 46 }, { 112, 60 }, { 127, 70 } };
    static const double north[][2] = { { 32, 32 }, { 26, 10 }, { 18, -20 }, { 14, -63 } };
    KlyTerrainBrush dirt = { .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 2.5f, .strength = 0.9f,
                             .hardness = 0.5f, .layer = 1 };
    for (int leg = 0; leg < 2; ++leg) {
        const double (*pts)[2] = leg ? north : path;
        int n = leg ? 4 : 5;
        for (int k = 0; k + 1 < n; ++k)
            for (int s = 0; s < 24; ++s) {
                double u = s / 24.0;
                kly_terrain_apply(t, &dirt, pts[k][0] + (pts[k + 1][0] - pts[k][0]) * u, pts[k][1] + (pts[k + 1][1] - pts[k][1]) * u, NULL);
            }
    }
    /* rock where the ground is steeper than ~28 degrees */
    for (int64_t gz = -64; gz <= 128; ++gz)
        for (int64_t gx = -64; gx <= 128; ++gx) {
            KlyVec3 nrm = kly_terrain_normal_at(t, (double)gx, (double)gz);
            if (nrm.y > 0.883f) continue;
            uint8_t w[KLY_TERRAIN_MAX_LAYERS];
            kly_terrain_get_splat(t, gx, gz, w);
            float steep = (0.883f - nrm.y) * 8.0f;
            uint32_t rock = (uint32_t)(255.0f * (steep > 1 ? 1 : steep));
            w[2] = (uint8_t)(w[2] > rock ? w[2] : rock);
            kly_terrain_set_splat(t, gx, gz, w);
        }
}

/* A zone file of the Outdoors world: its foliage section. */
static bool write_outdoor_zone(const char *root, KlyWorld *w, KlyZoneKey key, const KlyTerrain *t) {
    KlyIVec3 a = kly_world_zone_anchor(w, key);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(a, id, sizeof id);
    KlyStrBuf text = { 0 };
    kly_sb_appendf(&text, "zone \"%s\" world=\"%s\"\n", id, kly_world_key(w));
    story_entities(w, key, &text); /* the Meadow's portal and the death trigger */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *sec = kly_kdl_add(&doc, NULL, "section");
    kly_kdl_arg(&doc, sec, kly_kdl_str(&doc, "foliage"));
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, key, &n);
    kly_terrain_foliage_write(inst, n, kly_terrain_settings(t), &doc, sec);
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    KlyStrBuf path = { 0 };
    kly_project_zone_path(w, a, "", &path);
    bool ok = put_sb(root, kly_sb_cstr(&path) + (kly_sb_cstr(&path)[0] == '/'), &text);
    kly_sb_free(&path);
    kly_sb_free(&text);
    return ok;
}

static bool outdoors(const char *root, KlyProject *p) {
    /* Step 8: a second world with its own grid, and terrain tiles aligned to
     * the zone footprints: one heightfield tile per zone column, foliage
     * scattered into the zones it stands in. */
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .display_name = "Outdoors",
                                                              .cell_size = { 64, 32, 64 }, .seed = 8 });
    kly_kdl_add(kly_world_extras(w), NULL, "tileset");
    kly_kdl_arg(kly_world_extras(w), kly_world_extras(w)->root.last_child, kly_kdl_str(kly_world_extras(w), "terrain"));
    world_sky(w, true);
    KlyTileset ts;
    KlyTilesetError err;
    if (!kly_tileset_parse(&ts, KLY_STR(terrain_text), &err)) {
        kly_log_error("example: terrain tileset line %u: %s", err.line, err.msg);
        kly_tileset_free(&ts);
        return false;
    }
    KlyStrBuf tsb = { 0 };
    kly_tileset_write(&ts, &tsb);
    bool ok = put_sb(root, "tilesets/terrain.ktiles", &tsb);
    kly_sb_free(&tsb);
    kly_tileset_free(&ts);
    KlyZoneKey keys[9];
    uint32_t n = 0;
    for (int z = -1; z <= 1 && ok; ++z)
        for (int x = -1; x <= 1 && ok; ++x) {
            KlyIVec3 c = kly_iv3(x, 0, z);
            ok = kly_world_zone_create(w, &c, 1, x == 0 && z == 0 ? "Meadow" : NULL, &keys[n++]);
        }
    KlyTerrainSettings s = outdoor_settings();
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = ok ? kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root }) : NULL;
    ok = ok && t;
    if (ok) {
        outdoor_shape(t);
        ok = kly_terrain_save(t);
        for (uint32_t i = 0; i < n && ok; ++i) {
            kly_terrain_scatter_zone(t, keys[i]);
            ok = write_outdoor_zone(root, w, keys[i], t);
        }
    }
    kly_terrain_destroy(t);
    return ok;
}

/* Step 10's spirit world: paired with Main (same cells), so a shift between
 * them keeps the position. Bare floors and a ring of pillars. */
static bool spirit(const char *root, KlyProject *p) {
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Spirit", .display_name = "Spirit",
                                                              .cell_size = { 32, 16, 32 }, .overlap_m = 4, .seed = 3 });
    const char *names[] = { "Spirit Hall", "Spirit Gallery", "Spirit Library" };
    bool ok = true;
    uint64_t pillar = asset_guid("kit/pillar.gltf");
    for (int i = 0; i < 3 && ok; ++i) {
        KlyIVec3 c = kly_iv3(i, 0, 0);
        KlyZoneKey k;
        ok = kly_world_zone_create(w, &c, 1, names[i], &k);
        char id[KLY_ZONE_ID_MAX];
        kly_zone_id_format(c, id, sizeof id);
        KlyStrBuf text = { 0 };
        kly_sb_appendf(&text, "zone \"%s\" world=\"Spirit\"\n", id);
        ground_entity(&text, SPIRIT_GUID_BASE + (uint64_t)i * 16, 16.0f, 0.2f, 16.0f);
        for (int j = 0; j < 4; ++j)
            kly_sb_appendf(&text,
                           "entity %llu {\n"
                           "    KlyTransform { pos %.1f 0.2 %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                           "    KlyStaticMesh asset=%llu mesh=0\n"
                           "}\n",
                           (unsigned long long)(SPIRIT_GUID_BASE + (uint64_t)i * 16 + 1 + (uint64_t)j),
                           (double)(j & 1 ? 24.0f : 8.0f), (double)(j & 2 ? 24.0f : 8.0f), (unsigned long long)pillar);
        KlyStrBuf path = { 0 };
        kly_project_zone_path(w, c, "", &path);
        ok = ok && put_sb(root, kly_sb_cstr(&path) + (kly_sb_cstr(&path)[0] == '/'), &text);
        kly_sb_free(&path);
        kly_sb_free(&text);
    }
    return ok && kly_project_pair_worlds(p, "Main", "Spirit", false);
}

/* The hall's portal and the Meadow's, linked across worlds (links.klinks). */
static void link_portals(KlyProject *p) {
    KlyKdlDoc *d = kly_project_link_extras(p);
    KlyKdlNode *n = kly_kdl_add(d, NULL, "portal");
    kly_kdl_prop(d, n, "a", kly_kdl_uint(PORTAL_HALL_GUID));
    kly_kdl_prop(d, n, "b", kly_kdl_uint(PORTAL_MEADOW_GUID));
    kly_kdl_prop(d, n, "zone-a", kly_kdl_str(d, "w:Main/x+0000.y+0000.z+0000"));
    kly_kdl_prop(d, n, "zone-b", kly_kdl_str(d, "w:Outdoors/x+0000.y+0000.z+0000"));
}

/* The death sequence's blend: a dissolve into the spirit world's tint. */
static const char shift_death_kfx[] =
    "kfx version=1\n"
    "composite \"dissolve\"\n"
    "duration 1.5\n"
    "curve \"t\" {\n"
    "    key 0 0 interp=\"smooth\"\n"
    "    key 1 1\n"
    "}\n"
    "post \"Spirit\" desaturate=0.6 distortion=0.1 {\n"
    "    tint 0.6 0.7 1.0\n"
    "}\n"
    "cue \"sfx/shift_whoosh\" at=0.0\n";

static const char hud_kui[] =
    "box id=\"hud\" position=\"absolute\" left=16 top=16 padding=8 gap=4 direction=\"column\" {\n"
    "    text id=\"health\" bind=\"player.JacVitals.health\" format=\"Health {0:.0}\"\n"
    "    text id=\"deaths\" bind=\"player.JacVitals.deaths\" format=\"Deaths {0}\"\n"
    "}\n";

/* Jac as the creator saves them: a .kchar of parameters (no meshes). */
static void jac_character(KlyStrBuf *out) {
    KlyCharacter c;
    kly_char_init(&c);
    c.seed = 0x4a4143;
    c.shape.height = 1.70f;
    c.shape.muscle = 0.4f;
    c.shape.shoulder_width = 0.1f;
    c.shape.nose_bridge = 0.2f;
    c.skin.tone = 0.62f;
    c.skin.undertone = KLY_CHAR_UNDERTONE_WARM;
    c.skin.freckles = 0.25f;
    c.hair.style = KLY_CHAR_HAIR_CURLY;
    c.hair.length = 0.35f;
    c.hair.melanin = 0.85f;
    c.hair.redness = 0.3f;
    c.eyes.iris = kly_v3(0.36f, 0.24f, 0.12f);
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.22f, 0.45f, 0.62f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.25f, 0.22f, 0.20f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_SHOES, kly_v3(0.85f, 0.82f, 0.75f));
    kly_char_write_kdl(&c, out);
    kly_char_fini(&c);
}

static bool story_files(const char *root, KlyProject *p) {
    link_portals(p);
    kly_project_add_module(p, "jac_game");
    char meta[160];
    snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"unknown\" hash=0\n",
             (unsigned long long)asset_guid("fx/shift_death.kfx"));
    KlyStrBuf jac = { 0 };
    jac_character(&jac);
    char jmeta[160];
    snprintf(jmeta, sizeof jmeta, "asset version=1 guid=%llu type=\"character\" hash=0\n",
             (unsigned long long)asset_guid("characters/jac.kchar"));
    bool ok = put_sb(root, "assets/characters/jac.kchar", &jac) &&
              put(root, "assets/characters/jac.kchar.kmeta", jmeta, strlen(jmeta));
    kly_sb_free(&jac);
    return ok && cine_assets(root) && material_assets(root) && put(root, "assets/fx/shift_death.kfx", shift_death_kfx, strlen(shift_death_kfx)) &&
           put(root, "assets/fx/shift_death.kfx.kmeta", meta, strlen(meta)) &&
           put(root, "ui/hud.kui", hud_kui, strlen(hud_kui));
}

static const char input_text[] =
    "action \"move_x\" kind=\"axis\" {\n"
    "    key \"D\"\n    key \"A\" scale=-1.0\n    gamepad-axis \"left_x\" deadzone=0.2\n}\n"
    "action \"move_z\" kind=\"axis\" {\n"
    "    key \"S\"\n    key \"W\" scale=-1.0\n    gamepad-axis \"left_y\" deadzone=0.2\n}\n"
    "action \"move_y\" kind=\"axis\" {\n    key \"E\"\n    key \"Q\" scale=-1.0\n}\n"
    "action \"jump\" kind=\"button\" {\n    key \"Space\"\n    gamepad-button \"south\"\n}\n"
    "action \"look_x\" kind=\"axis\" clamp=#false {\n    mouse-axis \"x\" scale=0.1\n    gamepad-axis \"right_x\" deadzone=0.2\n}\n";

/* The shipped shader cache (shaders/compiled, see kly/shader_graph.h): the
 * SPIR-V of every shader graph under assets/materials, compiled from
 * scratch with slangc (a private cache under .klyto, removed below), so a
 * copy of the example draws its materials without slangc. Without slangc
 * the committed files stay as they are. The cache is keyed by the
 * material contract's sources too: a contract change needs a regeneration
 * (the example test says so). */
static bool shipped_shaders(const char *root) {
    if (!kly_shader_graph_slangc_available()) return true;
    KlyStrBuf dir = { 0 }, cache = { 0 }, ship = { 0 };
    kly_path_join(&dir, root, "assets/materials");
    kly_path_join(&cache, root, ".klyto/gen-shaders");
    kly_path_join(&ship, root, "shaders/compiled");
    kly_fs_remove_tree(kly_sb_cstr(&cache));
    kly_fs_remove_tree(kly_sb_cstr(&ship)); /* nothing stale stays */
    kly_fs_mkdirs(kly_sb_cstr(&ship));
    /* compiles must not read or fill another project's shipped cache */
    char prev_ship[1024];
    snprintf(prev_ship, sizeof prev_ship, "%s", kly_shader_graph_shipped_dir() ? kly_shader_graph_shipped_dir() : "");
    kly_shader_graph_set_shipped_dir(NULL);
    KlyTypeRegistry *types = kly_types_create();
    KlyGraphRegistry *reg = kly_graph_registry_create(types);
    kly_shader_graph_register(reg);
    KlyPathList names = { 0 };
    bool ok = kly_fs_list(kly_sb_cstr(&dir), &names);
    kly_vec_foreach(char *, n, &names) {
        KlyStr nm = kly_str(*n);
        if (!kly_str_eq_c(kly_path_extension(nm), "kgraph")) continue;
        KlyStrBuf path = { 0 };
        kly_path_join(&path, kly_sb_cstr(&dir), *n);
        size_t size = 0;
        char *text = kly_fs_read(kly_sb_cstr(&path), &size);
        char type[32];
        if (text && kly_shader_graph_file_type((KlyStr){ text, size }, type, sizeof type) && strcmp(type, KLY_SHADER_GRAPH_TYPE) == 0) {
            KlyStrBuf errs = { 0 };
            KlyGraph *g = kly_graph_load(reg, (KlyStr){ text, size }, &errs);
            kly_sb_free(&errs);
            KlyShaderGraphOutput out;
            bool built = g && kly_shader_graph_build(g, &(KlyShaderCompileDesc){ .cache_dir = kly_sb_cstr(&cache) }, &out);
            if (built) {
                char rel[64];
                snprintf(rel, sizeof rel, "%016llx.spv", (unsigned long long)kly_shader_graph_cache_key(out.source));
                KlyStrBuf spv = { 0 };
                kly_path_join(&spv, kly_sb_cstr(&ship), rel);
                ok = ok && kly_fs_write(kly_sb_cstr(&spv), out.data.spirv, out.data.spirv_size);
                kly_sb_free(&spv);
            } else {
                kly_log_error("example: %s does not compile", *n);
                ok = false;
            }
            if (g) kly_shader_graph_output_free(&out);
            kly_graph_destroy(g);
        }
        kly_free(text);
        kly_sb_free(&path);
    }
    kly_fs_list_free(&names);
    kly_graph_registry_destroy(reg);
    kly_types_destroy(types);
    kly_shader_graph_set_shipped_dir(prev_ship[0] ? prev_ship : NULL);
    kly_fs_remove_tree(kly_sb_cstr(&cache));
    kly_sb_free(&dir);
    kly_sb_free(&cache);
    kly_sb_free(&ship);
    return ok;
}

bool kly_example_jac_generate(const char *root) {
    kly_fs_mkdirs(root);
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Jac's First Session" });
    bool ok = write_assets(root) && interior(root, p) && outdoors(root, p) && spirit(root, p) && story_files(root, p);
    ok = ok && kly_project_save(p, root);
    ok = ok && put(root, "input.kdl", input_text, strlen(input_text));
    ok = ok && put(root, ".gitignore", ".klyto/\nsettings.user\n", strlen(".klyto/\nsettings.user\n"));
    ok = ok && shipped_shaders(root);
    kly_project_destroy(p);
    /* Let the asset database settle the sidecars (content hashes); it keeps
     * the GUIDs written above. */
    kly_char_register_importer();
    kly_shader_graph_register_importers();
    KlyAssetDb *db = ok ? kly_assets_open(&(KlyAssetDbDesc){ .project_dir = root }) : NULL;
    if (db) kly_assets_close(db);
    KlyStrBuf cache = { 0 };
    kly_path_join(&cache, root, ".klyto");
    if (kly_fs_exists(kly_sb_cstr(&cache))) kly_fs_remove_tree(kly_sb_cstr(&cache));
    kly_sb_free(&cache);
    return ok && db;
}
