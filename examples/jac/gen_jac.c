/* Generates examples/jac: Jac's first session as far as the engine goes
 * today. Everything is text (KDL, and glTF with embedded base64 buffers)
 * but the kit's few small PNG textures, and the output is a pure function
 * of this file, so regenerating gives the same bytes.
 *
 *   project.kproj        "Jac's First Session": worlds Main and Outdoors
 *   input.kdl            move_x / move_y / move_z / jump
 *   CREDITS.md           who made what (the art packs below)
 *   tilesets/            interior kit (Room tool: walls, doors, floors,
 *                        ceilings) and a terrain kit
 *   assets/kit/          one glTF mesh per tile (UVs, chamfers, skirting,
 *                        cornices, casings, sills, window frames, ceiling
 *                        beams), the crate, pendant lamps, paintings,
 *                        plinths, benches, timber screens and bookcases;
 *                        .kmeta sidecars
 *   assets/kit/textures/ painterly plaster, floorboards, trim wood, stone
 *                        and two small landscapes, painted procedurally
 *   assets/thirdparty/   not written here: CC0 furniture and props that
 *                        `zig build example-assets -Dfetch-art` installs
 *                        (kly_example_jac_install_art); the zones place
 *                        them, and without them they are simply not drawn
 *   worlds/Main          32 x 16 x 32 m interior cells: "Entrance Hall",
 *                        "Gallery" and "Library", four one-storey rooms
 *                        (the hall, the Gallery, a passage and the
 *                        Library) painted with the Room tool and joined by
 *                        doors, dressed and lit
 *   worlds/Outdoors      64 x 32 x 64 m cells: a 3 x 3 grid of zones with
 *                        one heightfield terrain tile per zone footprint
 *                        (terrain/<column>.kterr): a level meadow in a bowl of
 *                        rolling hills, a dirt path, rocky slopes, a pond
 *                        in a reedy basin, foliage scattered into the
 *                        zones it stands in and groves planted by hand
 *   Both worlds' .kworld carry an `environment`: an afternoon sky with
 *   drifting clouds and the painterly grade (and a light haze outdoors);
 *   warm pendant lamps (KlyLight) light the rooms.
 *
 * Steps 9 and 10:
 *   assets/kit/portal    a frame with a KLY_PORTAL face; one portal in the
 *                        Entrance Hall and one in the Meadow, linked across
 *                        worlds in links.klinks
 *   worlds/Spirit        the spirit world, paired with Main (same cells)
 *   assets/fx/           shift_death.kfx, the death sequence's blend
 *   scripts/             the gameplay, one component script per file
 *                        (docs/scripting.md): the player controller and
 *                        vitals, the greeter, the doors (the entity every
 *                        door tile spawns, from interior.ktiles) and the death trigger by the
 *                        Meadow's pond, which shifts Jac to the Spirit world
 *   ui/hud.kui           the HUD, bound to the player's JacVitals, and a credits line
 *   assets/characters/jac.kchar  Jac, made in the character creator; the
 *                        JacController script gives the player this look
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
 *                        idle <-> wave on the `near` parameter (the
 *                        JacGreeter script sets it when Jac comes within 4 m), the wave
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
 *   once the JacController script takes over), the player's third-person camera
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
 *                        overrides): the water one for the tutorials (the
 *                        Meadow's pond itself is a KlyWater volume, kly/water.h),
 *                        the glow on both portal frames (KlyStaticMesh.material) */
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/timeline.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/procgen.h"
#include "kly/render.h"
#include "kly/shader_graph.h"
#include "kly/terrain.h"
#include "kly/tilebuild.h"
#include "kly/world.h"

#include <math.h>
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

/* ---- glTF boxes (the terrain kit and the portal frame) ---- */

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
    { "grass", { 0.3f, 0.6f, 0.25f }, { { -2, -0.5f, -2, 2, 0, 2 } }, 1 },
    { "flowers", { 0.35f, 0.62f, 0.3f },
      { { -2, -0.5f, -2, 2, 0, 2 }, { -1, 0, -1, -0.8f, 0.3f, -0.8f }, { 0.6f, 0, 0.4f, 0.8f, 0.3f, 0.6f } }, 3 },
    { "pond", { 0.2f, 0.4f, 0.7f }, { { -2, -0.6f, -2, 2, -0.2f, 2 } }, 1 },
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

/* ---- painterly textures ----
 *
 * The kit's materials sample small tileable textures the generator paints:
 * plaster, floor planks, dark trim wood and stone. Soft value noise
 * (procgen's fractal noise, and a stretched lattice of its own for strokes),
 * slanted brush strokes and a few quantised tones give them a painted look
 * rather than a photographic one. Integer hashing and float arithmetic only
 * (no libm), so every platform writes the same bytes; PNG with a small
 * deflate (fixed Huffman codes, LZ77). */

static uint32_t ihash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static float hash01(uint32_t a, uint32_t b, uint32_t seed) {
    return (float)(ihash(a * 0x9e3779b1u ^ ihash(b + 0x632be5abu * seed)) >> 8) * (1.0f / 16777216.0f);
}

static int32_t wrap(int32_t i, int32_t n) { return ((i % n) + n) % n; }

/* Value noise on a lattice that repeats every px by py cells. */
static float vnoise(float x, float y, int32_t px, int32_t py, uint32_t seed) {
    float fx = (float)(int32_t)x, fy = (float)(int32_t)y;
    if (fx > x) fx -= 1.0f;
    if (fy > y) fy -= 1.0f;
    int32_t ix = (int32_t)fx, iy = (int32_t)fy;
    float tx = x - fx, ty = y - fy;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    uint32_t x0 = (uint32_t)wrap(ix, px), x1 = (uint32_t)wrap(ix + 1, px);
    uint32_t y0 = (uint32_t)wrap(iy, py), y1 = (uint32_t)wrap(iy + 1, py);
    float a = hash01(x0, y0, seed), b = hash01(x1, y0, seed), c = hash01(x0, y1, seed), d = hash01(x1, y1, seed);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
}

/* Fractal noise over texture coordinates u, v in [0, 1): `period` cells at
 * the first octave, doubling (kly/procgen.h, tileable). */
static float fbm(float u, float v, int32_t period, int octaves, uint32_t seed) {
    return kly_procgen_fbm2(u * (float)period, v * (float)period, (uint32_t)period, (uint32_t)octaves, seed);
}

/* Brush strokes: noise stretched along the direction (2, 1) of the texture
 * (lattice periods that keep it tileable), long along, `across` thin. */
static float strokes(float u, float v, int32_t along, int32_t across, uint32_t seed) {
    float a = (2.0f * u + v) * (float)along, b = (-u + 2.0f * v) * (float)across;
    return vnoise(a, b, along, across, seed) * 0.65f + vnoise(a * 2.0f, b * 2.0f, along * 2, across * 2, seed + 1u) * 0.35f;
}

/* A few tones: the painted look (and smaller files). */
static float tones(float x, float steps) {
    float q = (float)(int32_t)(x * steps + 0.5f) / steps;
    return q * 0.6f + x * 0.4f;
}

static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }

typedef struct Texture {
    const char *name;
    uint32_t size;
    void (*paint)(float u, float v, float rgb[3]);
} Texture;

static void mix3(float *o, const float *a, const float *b, float t) {
    for (int i = 0; i < 3; ++i) o[i] = a[i] + (b[i] - a[i]) * t;
}

/* Warm lime plaster: broad mottling, soft diagonal strokes. */
static void paint_plaster(float u, float v, float rgb[3]) {
    static const float warm[3] = { 0.96f, 0.9f, 0.79f }, cool[3] = { 0.88f, 0.85f, 0.79f }, blush[3] = { 0.97f, 0.86f, 0.76f };
    float m = tones(fbm(u, v, 2, 4, 11u), 4.0f), s = strokes(u, v, 2, 7, 12u), b = fbm(u, v, 2, 2, 13u);
    mix3(rgb, cool, warm, m);
    float t[3];
    mix3(t, rgb, blush, clamp01((b - 0.45f) * 2.5f) * 0.45f);
    float k = 0.95f + 0.07f * s;
    for (int i = 0; i < 3; ++i) rgb[i] = t[i] * k;
}

/* Honey-coloured floorboards: eight per tile (a quarter metre wide),
 * staggered joints, a tint per board, soft long grain, dark seams. */
static void paint_planks(float u, float v, float rgb[3]) {
    static const float light[3] = { 0.8f, 0.6f, 0.4f }, dark[3] = { 0.52f, 0.35f, 0.22f };
    const float rows = 8.0f, px = 256.0f;
    float rv = v * rows;
    int32_t row = (int32_t)rv;
    float fv = rv - (float)row;
    float shifted = u + (float)(ihash((uint32_t)row * 31u + 7u) % 4u) * 0.25f + 0.125f;
    int32_t board = (int32_t)shifted;
    float fu = shifted - (float)board;
    float tint = hash01((uint32_t)wrap(board, 2), (uint32_t)row, 21u);
    float grain = vnoise(u * 4.0f, v * 96.0f, 4, 96, 22u) * 0.6f + vnoise(u * 8.0f, v * 48.0f, 8, 48, 23u) * 0.4f;
    float g = tones(clamp01(0.32f + 0.36f * tint + 0.22f * (grain - 0.5f)), 5.0f);
    mix3(rgb, dark, light, g);
    /* seams along the boards and joints across them, about two pixels */
    float dv = (fv < 0.5f ? fv : 1.0f - fv) * px / rows, du = (fu < 0.5f ? fu : 1.0f - fu) * px;
    float d = dv < du ? dv : du;
    float k = d < 1.0f ? 0.6f : d < 2.5f ? 0.86f : 1.0f;
    float lift = 0.97f + 0.06f * fbm(u, v, 2, 2, 24u);
    for (int i = 0; i < 3; ++i) rgb[i] *= k * lift;
}

/* Dark trim wood: walnut with grain along U. */
static void paint_wood(float u, float v, float rgb[3]) {
    static const float light[3] = { 0.52f, 0.34f, 0.2f }, dark[3] = { 0.3f, 0.18f, 0.1f };
    float grain = vnoise(u * 4.0f, v * 48.0f, 4, 48, 31u) * 0.7f + vnoise(u * 8.0f, v * 96.0f, 8, 96, 32u) * 0.3f;
    float g = tones(clamp01(0.3f + 0.55f * grain + 0.2f * (fbm(u, v, 2, 3, 33u) - 0.5f)), 5.0f);
    mix3(rgb, dark, light, g);
}

/* Soft sandstone blocks, half a metre by a quarter, mortar between. */
static void paint_stone(float u, float v, float rgb[3]) {
    static const float light[3] = { 0.84f, 0.77f, 0.64f }, dark[3] = { 0.64f, 0.58f, 0.5f },
                       mortar[3] = { 0.74f, 0.7f, 0.62f };
    float rv = v * 4.0f;
    int32_t row = (int32_t)rv;
    float fv = rv - (float)row, su = u * 2.0f + (row & 1 ? 0.5f : 0.0f);
    int32_t col = (int32_t)su;
    float fu = su - (float)col;
    float tint = hash01((uint32_t)wrap(col, 2), (uint32_t)row, 41u);
    float m = tones(clamp01(0.2f + 0.6f * tint + 0.4f * (fbm(u, v, 4, 4, 42u) - 0.5f)), 5.0f);
    mix3(rgb, dark, light, m);
    float eu = (fu < 0.5f ? fu : 1.0f - fu) * 64.0f, ev = (fv < 0.5f ? fv : 1.0f - fv) * 32.0f;
    float e = eu < ev ? eu : ev;
    if (e < 1.5f) mix3(rgb, rgb, mortar, 1.0f);
    else if (e < 3.5f)
        for (int i = 0; i < 3; ++i) rgb[i] *= 0.9f + 0.05f * (e - 1.5f);
}

/* Two small landscapes for the Gallery's walls: a sky graded to a warm
 * horizon, a low sun, and layered hills (or a sea under cliffs) whose
 * edges wander, flat painted bands with soft strokes. */
static float ridge(float u, float base, float amp, int32_t period, uint32_t seed) {
    return base + amp * (fbm(u, 0.37f, period, 3, seed) - 0.5f);
}

static void paint_sky(float u, float v, float rgb[3], float sun_u, float sun_v) {
    static const float top[3] = { 0.42f, 0.6f, 0.82f }, horizon[3] = { 0.98f, 0.84f, 0.62f };
    mix3(rgb, top, horizon, tones(clamp01(v * 1.6f), 5.0f));
    float du = (u - sun_u) * 1.33f, dv = v - sun_v, d2 = du * du + dv * dv;
    static const float sun[3] = { 1.0f, 0.95f, 0.78f };
    if (d2 < 0.0049f) mix3(rgb, rgb, sun, 1.0f);
    else if (d2 < 0.02f) mix3(rgb, rgb, sun, (0.02f - d2) / 0.0151f * 0.5f);
    float cloud = strokes(u, v, 2, 10, 51u);
    if (v < 0.4f && cloud > 0.62f) mix3(rgb, rgb, (const float[3]){ 1.0f, 0.96f, 0.9f }, (cloud - 0.62f) * 3.0f);
}

static void paint_hills(float u, float v, float rgb[3]) {
    paint_sky(u, v, rgb, 0.7f, 0.42f);
    static const float far[3] = { 0.55f, 0.62f, 0.7f }, mid[3] = { 0.45f, 0.62f, 0.38f }, near[3] = { 0.32f, 0.5f, 0.24f },
                       field[3] = { 0.78f, 0.7f, 0.36f };
    const float *layers[4] = { far, mid, field, near };
    const float base[4] = { 0.5f, 0.6f, 0.72f, 0.82f }, amp[4] = { 0.12f, 0.1f, 0.06f, 0.12f };
    for (int i = 0; i < 4; ++i)
        if (v > ridge(u, base[i], amp[i], 3 + i, 60u + (uint32_t)i)) {
            float s = 0.94f + 0.1f * strokes(u, v, 2, 14, 70u + (uint32_t)i);
            for (int c = 0; c < 3; ++c) rgb[c] = layers[i][c] * s;
        }
}

static void paint_sea(float u, float v, float rgb[3]) {
    paint_sky(u, v, rgb, 0.3f, 0.5f);
    static const float sea[3] = { 0.24f, 0.46f, 0.6f }, glint[3] = { 0.95f, 0.86f, 0.66f }, cliff[3] = { 0.62f, 0.52f, 0.42f },
                       grass[3] = { 0.42f, 0.56f, 0.3f };
    if (v > 0.56f) {
        mix3(rgb, sea, (const float[3]){ 0.16f, 0.32f, 0.46f }, clamp01((v - 0.56f) * 2.2f));
        float w = strokes(u, v * 3.0f, 3, 6, 80u);
        if (w > 0.66f && u > 0.18f && u < 0.42f) mix3(rgb, rgb, glint, (w - 0.66f) * 2.5f);
    }
    float edge = 0.62f + 0.18f * u + 0.06f * (fbm(u, v, 4, 3, 81u) - 0.5f); /* cliffs from the right */
    if (u > edge - 0.3f * (1.0f - v)) {
        float s = 0.9f + 0.15f * strokes(u, v, 2, 12, 82u);
        for (int c = 0; c < 3; ++c) rgb[c] = cliff[c] * s;
        if (v < ridge(u, 0.4f, 0.08f, 3, 83u) + 0.06f) mix3(rgb, rgb, grass, 1.0f);
    }
}

static const Texture textures[] = {
    { "plaster", 128, paint_plaster },
    { "planks", 256, paint_planks },
    { "wood", 128, paint_wood },
    { "stone", 128, paint_stone },
    { "painting_hills", 128, paint_hills },
    { "painting_sea", 128, paint_sea },
};

/* -- PNG -- */

static uint32_t crc32_update(uint32_t c, const uint8_t *d, size_t n) {
    c = ~c;
    for (size_t i = 0; i < n; ++i) {
        c ^= d[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

typedef struct BitW {
    ByteVec *out;
    uint32_t acc, n;
} BitW;

static void bits(BitW *w, uint32_t v, uint32_t n) {
    w->acc |= v << w->n;
    w->n += n;
    while (w->n >= 8) {
        kly_vec_push(w->out, (uint8_t)w->acc);
        w->acc >>= 8;
        w->n -= 8;
    }
}

/* A Huffman code: most significant bit first. */
static void code(BitW *w, uint32_t c, uint32_t len) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < len; ++i) r |= ((c >> i) & 1u) << (len - 1 - i);
    bits(w, r, len);
}

static void literal(BitW *w, uint32_t v) { /* the fixed literal / length code */
    if (v < 144) code(w, 0x30 + v, 8);
    else if (v < 256) code(w, 0x190 + v - 144, 9);
    else if (v < 280) code(w, v - 256, 7);
    else code(w, 0xc0 + v - 280, 8);
}

static void match(BitW *w, uint32_t len, uint32_t dist) {
    static const uint16_t lbase[29] = { 3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dbase[30] = { 1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    uint32_t i = 28;
    while (lbase[i] > len) --i;
    literal(w, 257 + i);
    bits(w, len - lbase[i], lext[i]);
    uint32_t j = 29;
    while (dbase[j] > dist) --j;
    code(w, j, 5);
    bits(w, dist - dbase[j], dext[j]);
}

/* zlib stream of one fixed-Huffman deflate block, greedy LZ77 over a 32 KiB
 * window (hash chains, bounded search). */
static void zlib_compress(const uint8_t *d, uint32_t n, ByteVec *out) {
    enum { HBITS = 15, WIN = 32768, MAXLEN = 258, CHAIN = 48 };
    kly_vec_push(out, 0x78);
    kly_vec_push(out, 0x01);
    BitW w = { out, 0, 0 };
    bits(&w, 1, 1); /* final block */
    bits(&w, 1, 2); /* fixed codes */
    int32_t *head = kly_alloc(sizeof(int32_t) << HBITS), *prev = kly_alloc(sizeof(int32_t) * (n ? n : 1));
    for (uint32_t i = 0; i < (1u << HBITS); ++i) head[i] = -1;
    uint32_t i = 0;
#define JAC_HASH3(p) ((((uint32_t)d[p] << 10) ^ ((uint32_t)d[(p) + 1] << 5) ^ d[(p) + 2]) & ((1u << HBITS) - 1))
    while (i < n) {
        uint32_t best = 0, dist = 0;
        if (i + 2 < n) {
            uint32_t h = JAC_HASH3(i);
            int32_t c = head[h];
            for (int k = 0; k < CHAIN && c >= 0 && i - (uint32_t)c <= WIN; ++k, c = prev[c]) {
                uint32_t l = 0, lim = n - i < MAXLEN ? n - i : MAXLEN;
                while (l < lim && d[(uint32_t)c + l] == d[i + l]) ++l;
                if (l > best) best = l, dist = i - (uint32_t)c;
                if (l == lim) break;
            }
        }
        uint32_t step = best >= 3 ? best : 1;
        if (best >= 3) match(&w, best, dist);
        else literal(&w, d[i]);
        for (uint32_t k = 0; k < step; ++k, ++i)
            if (i + 2 < n) {
                uint32_t h = JAC_HASH3(i);
                prev[i] = head[h];
                head[h] = (int32_t)i;
            }
    }
#undef JAC_HASH3
    literal(&w, 256);
    if (w.n) bits(&w, 0, 8 - w.n);
    kly_free(head);
    kly_free(prev);
    uint32_t a = 1, b = 0;
    for (uint32_t k = 0; k < n; ++k) a = (a + d[k]) % 65521u, b = (b + a) % 65521u;
    uint32_t adler = b << 16 | a;
    for (int k = 3; k >= 0; --k) kly_vec_push(out, (uint8_t)(adler >> (8 * k)));
}

static void be32(ByteVec *b, uint32_t v) {
    for (int k = 3; k >= 0; --k) kly_vec_push(b, (uint8_t)(v >> (8 * k)));
}

static void png_chunk(ByteVec *out, const char *type, const uint8_t *d, uint32_t n) {
    be32(out, n);
    uint32_t at = out->len;
    for (int k = 0; k < 4; ++k) kly_vec_push(out, (uint8_t)type[k]);
    for (uint32_t k = 0; k < n; ++k) kly_vec_push(out, d[k]);
    be32(out, crc32_update(0, out->data + at, n + 4));
}

/* RGB, 8 bits; each row filtered with whichever of none / sub / up / paeth
 * leaves the smallest residuals. */
static void png_rgb(const uint8_t *rgb, uint32_t w, uint32_t h, ByteVec *out) {
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    for (int k = 0; k < 8; ++k) kly_vec_push(out, sig[k]);
    uint8_t ihdr[13] = { 0 };
    for (int k = 0; k < 4; ++k) ihdr[k] = (uint8_t)(w >> (24 - 8 * k)), ihdr[4 + k] = (uint8_t)(h >> (24 - 8 * k));
    ihdr[8] = 8, ihdr[9] = 2;
    png_chunk(out, "IHDR", ihdr, 13);
    uint32_t stride = w * 3;
    ByteVec raw = { 0 };
    uint8_t *row = kly_alloc(stride);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *cur = rgb + (size_t)y * stride, *up = y ? cur - stride : NULL;
        uint32_t best_cost = ~0u;
        uint8_t best = 0;
        for (uint8_t f = 0; f < 5; ++f) {
            if (f == 3) continue;
            uint32_t cost = 0;
            for (uint32_t x = 0; x < stride; ++x) {
                int a = x >= 3 ? cur[x - 3] : 0, b = up ? up[x] : 0, c = x >= 3 && up ? up[x - 3] : 0;
                int p = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : 0;
                if (f == 4) {
                    int pp = a + b - c, pa = pp > a ? pp - a : a - pp, pb = pp > b ? pp - b : b - pp, pc = pp > c ? pp - c : c - pp;
                    p = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                }
                int r = (int8_t)(uint8_t)(cur[x] - p);
                cost += (uint32_t)(r < 0 ? -r : r);
            }
            if (cost < best_cost) best_cost = cost, best = f;
        }
        kly_vec_push(&raw, best);
        for (uint32_t x = 0; x < stride; ++x) {
            int a = x >= 3 ? cur[x - 3] : 0, b = up ? up[x] : 0, c = x >= 3 && up ? up[x - 3] : 0;
            int p = best == 0 ? 0 : best == 1 ? a : best == 2 ? b : 0;
            if (best == 4) {
                int pp = a + b - c, pa = pp > a ? pp - a : a - pp, pb = pp > b ? pp - b : b - pp, pc = pp > c ? pp - c : c - pp;
                p = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            kly_vec_push(&raw, (uint8_t)(cur[x] - p));
        }
    }
    kly_free(row);
    ByteVec z = { 0 };
    zlib_compress(raw.data, raw.len, &z);
    png_chunk(out, "IDAT", z.data, z.len);
    png_chunk(out, "IEND", NULL, 0);
    kly_vec_free(&raw);
    kly_vec_free(&z);
}

static void texture_png(const Texture *t, ByteVec *out) {
    uint32_t n = t->size;
    uint8_t *px = kly_alloc((size_t)n * n * 3);
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x) {
            float rgb[3];
            t->paint(((float)x + 0.5f) / (float)n, ((float)y + 0.5f) / (float)n, rgb);
            for (int c = 0; c < 3; ++c) px[((size_t)y * n + x) * 3 + (size_t)c] = (uint8_t)(clamp01(rgb[c]) * 255.0f + 0.5f);
        }
    png_rgb(px, n, n, out);
    kly_free(px);
}

/* ---- the architecture kit ----
 *
 * Tile meshes (2 x 4 x 2 m cells, origin on the cell's floor at its centre)
 * and props built from chamfered boxes and lathed shapes, with UVs mapped
 * from tile-local positions so neighbouring tiles' textures line up (every
 * texture repeats a whole number of times per 2 m). Each piece is split by
 * material, and the dressing (skirting, rails, casings, sills, frames,
 * beams) is marked kly_detail: it is drawn but adds no collision, so tiles
 * collide as plain walls, floors and ceilings.
 *
 * Floors and ceilings reach 0.85 m past their cell on every side, under and
 * over the walls next to them: walls stand in the middle of their cells
 * (0.4 m thick), so a cell-sized ceiling stopped 0.8 m short of the wall
 * and the sky showed through the strip between them (the light that leaked
 * along the hall's ceiling). Overlapping neighbours are coplanar with the
 * same texture at the same place, so the overlap doesn't show. */

enum {
    MAT_WALL, MAT_CEILING, MAT_FLOOR, MAT_TRIM, MAT_STONE, MAT_IRON, MAT_GLOW, MAT_SHADE, MAT_DOOR, MAT_CRATE, MAT_HILLS, MAT_SEA,
    MAT_BOOK_RED, MAT_BOOK_GREEN, MAT_BOOK_BLUE, MAT_BOOK_OCHRE, MAT_COUNT
};

typedef struct KitMaterial {
    const char *name;
    const char *texture;       /* textures[] name, or NULL */
    float color[3];
    float metallic, roughness;
    float emissive[3];
    float strength;            /* KHR_materials_emissive_strength */
    float metres;              /* one texture repeat, metres (along U) */
    float metres_v;            /* along V, when not the same */
    float offset[2];           /* added to the UVs */
} KitMaterial;

static const KitMaterial kit_materials[MAT_COUNT] = {
    [MAT_WALL] = { "plaster", "plaster", { 0.98f, 0.92f, 0.82f }, 0.0f, 0.92f, { 0 }, 0, 2.0f },
    [MAT_CEILING] = { "ceiling", "plaster", { 1.0f, 0.98f, 0.95f }, 0.0f, 0.95f, { 0 }, 0, 2.0f },
    [MAT_FLOOR] = { "floorboards", "planks", { 0.95f, 0.92f, 0.9f }, 0.0f, 0.74f, { 0 }, 0, 2.0f },
    [MAT_TRIM] = { "trim", "wood", { 1.0f, 1.0f, 1.0f }, 0.0f, 0.78f, { 0 }, 0, 1.0f },
    [MAT_STONE] = { "stone", "stone", { 1.0f, 1.0f, 1.0f }, 0.0f, 0.85f, { 0 }, 0, 1.0f },
    [MAT_IRON] = { "iron", NULL, { 0.16f, 0.15f, 0.14f }, 0.6f, 0.48f, { 0 }, 0, 1.0f },
    [MAT_GLOW] = { "lamp_glow", NULL, { 1.0f, 0.86f, 0.62f }, 0.0f, 0.5f, { 1.0f, 0.72f, 0.42f }, 12.0f, 1.0f },
    [MAT_SHADE] = { "lamp_shade", NULL, { 0.95f, 0.8f, 0.55f }, 0.0f, 0.7f, { 1.0f, 0.7f, 0.4f }, 1.5f, 1.0f },
    [MAT_DOOR] = { "door_boards", "planks", { 0.72f, 0.62f, 0.56f }, 0.0f, 0.6f, { 0 }, 0, 2.0f },
    [MAT_CRATE] = { "crate_boards", "planks", { 0.95f, 0.88f, 0.76f }, 0.0f, 0.7f, { 0 }, 0, 1.0f },
    /* the canvases: one picture over 1.2 x 0.9 m, centred */
    [MAT_HILLS] = { "canvas_hills", "painting_hills", { 1.0f, 1.0f, 1.0f }, 0.0f, 0.9f, { 0 }, 0, 1.2f, 0.9f, { 0.5f, 0.5f } },
    [MAT_SEA] = { "canvas_sea", "painting_sea", { 1.0f, 1.0f, 1.0f }, 0.0f, 0.9f, { 0 }, 0, 1.2f, 0.9f, { 0.5f, 0.5f } },
    /* book bindings, over the wood texture's grain */
    [MAT_BOOK_RED] = { "binding_red", "wood", { 0.78f, 0.3f, 0.24f }, 0.0f, 0.7f, { 0 }, 0, 1.0f },
    [MAT_BOOK_GREEN] = { "binding_green", "wood", { 0.36f, 0.56f, 0.38f }, 0.0f, 0.7f, { 0 }, 0, 1.0f },
    [MAT_BOOK_BLUE] = { "binding_blue", "wood", { 0.32f, 0.42f, 0.66f }, 0.0f, 0.7f, { 0 }, 0, 1.0f },
    [MAT_BOOK_OCHRE] = { "binding_ochre", "wood", { 0.95f, 0.78f, 0.44f }, 0.0f, 0.7f, { 0 }, 0, 1.0f },
};

typedef KlyVec(float) FloatVec;
typedef KlyVec(uint32_t) IndexVec;

typedef struct KitPart {
    FloatVec pos, nrm, uv;
    IndexVec idx;
    KlyMap seen;               /* vertex hash -> index */
} KitPart;

typedef struct KitMesh {
    KitPart part[MAT_COUNT][2];  /* [material][detail] */
    bool detail;                 /* what's added now is dressing */
    bool swap_uv;                /* planks run along Y (doors) */
} KitMesh;

static void kit_mesh_free(KitMesh *m) {
    for (int i = 0; i < MAT_COUNT; ++i)
        for (int d = 0; d < 2; ++d) {
            KitPart *p = &m->part[i][d];
            kly_vec_free(&p->pos);
            kly_vec_free(&p->nrm);
            kly_vec_free(&p->uv);
            kly_vec_free(&p->idx);
            kly_map_free(&p->seen);
        }
}

static void v3sub(float *o, const float *a, const float *b) { o[0] = a[0] - b[0], o[1] = a[1] - b[1], o[2] = a[2] - b[2]; }
static void v3cross(float *o, const float *a, const float *b) {
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
static float v3dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* Planar UVs by the dominant axis of `dir`: walls U along the wall, V down;
 * floors and ceilings X and Z. */
static void kit_uv(const KitMesh *m, int mat, const float *p, const float *dir, float *uv) {
    float ax = dir[0] < 0 ? -dir[0] : dir[0], ay = dir[1] < 0 ? -dir[1] : dir[1], az = dir[2] < 0 ? -dir[2] : dir[2];
    float s = 1.0f / kit_materials[mat].metres;
    float u, v;
    if (ay >= ax && ay >= az) u = p[0], v = p[2];
    else if (ax >= az) u = p[2], v = -p[1];
    else u = p[0], v = -p[1];
    if (m->swap_uv) {
        float t = u;
        u = v, v = t;
    }
    const KitMaterial *km = &kit_materials[mat];
    float sv = km->metres_v > 0 ? 1.0f / km->metres_v : s;
    uv[0] = u * s + km->offset[0], uv[1] = v * sv + km->offset[1];
}

/* A vertex of the part being built, shared with an identical one already
 * there (smaller files). */
static uint32_t kit_vertex(KitMesh *m, int mat, const float *p, const float *n, const float *dir) {
    KitPart *k = &m->part[mat][m->detail];
    float v[8];
    memcpy(v, p, 12);
    memcpy(v + 3, n, 12);
    kit_uv(m, mat, p, dir, v + 6);
    for (int i = 0; i < 8; ++i) v[i] += 0.0f; /* -0 is 0 */
    uint64_t key = kly_hash_bytes(v, sizeof v, 0x6b6974u) | 1u, at;
    while (kly_map_get(&k->seen, key, &at)) {
        uint32_t i = (uint32_t)at;
        if (memcmp(&k->pos.data[i * 3], v, 12) == 0 && memcmp(&k->nrm.data[i * 3], v + 3, 12) == 0 &&
            memcmp(&k->uv.data[i * 2], v + 6, 8) == 0)
            return i;
        key = kly_hash_bytes(&key, sizeof key, 1) | 1u; /* a collision: probe on */
    }
    uint32_t i = k->pos.len / 3;
    for (int a = 0; a < 3; ++a) {
        kly_vec_push(&k->pos, v[a]);
        kly_vec_push(&k->nrm, v[3 + a]);
    }
    kly_vec_push(&k->uv, v[6]);
    kly_vec_push(&k->uv, v[7]);
    kly_map_set(&k->seen, key, i);
    return i;
}

/* A polygon (3 or 4 corners, convex), wound to face `dir`; per-corner normals. */
static void kit_poly(KitMesh *m, int mat, const float (*p)[3], const float (*n)[3], int count, const float *dir) {
    float e1[3], e2[3], c[3];
    v3sub(e1, p[1], p[0]);
    v3sub(e2, p[2], p[0]);
    v3cross(c, e1, e2);
    if (v3dot(c, c) < 1e-12f && count == 4) { /* first three corners in a line */
        v3sub(e2, p[3], p[0]);
        v3cross(c, e1, e2);
    }
    if (v3dot(c, c) < 1e-12f) return;
    bool flip = v3dot(c, dir) < 0.0f;
    uint32_t v[4];
    for (int i = 0; i < count; ++i) v[i] = kit_vertex(m, mat, p[i], n[i], dir);
    KitPart *k = &m->part[mat][m->detail];
    for (int t = 0; t + 2 < count; ++t) {
        uint32_t a = v[0], b = v[t + 1], d = v[t + 2];
        kly_vec_push(&k->idx, a);
        kly_vec_push(&k->idx, flip ? d : b);
        kly_vec_push(&k->idx, flip ? b : d);
    }
}

/* A box from lo to hi with its edges chamfered by r[axis] (0: that axis's
 * faces stay sharp-edged): a smaller box grown by an octahedron. The
 * chamfers take the normals of the faces they join, so they shade round. */
static void kit_box(KitMesh *m, int mat, const float lo[3], const float hi[3], const float r[3]) {
    float in_lo[3], in_hi[3];
    for (int a = 0; a < 3; ++a) in_lo[a] = lo[a] + r[a], in_hi[a] = hi[a] - r[a];
    for (int a = 0; a < 3; ++a)
        for (int s = 0; s < 2; ++s) { /* faces */
            int b = (a + 1) % 3, c = (a + 2) % 3;
            if (in_hi[b] - in_lo[b] < 1e-6f || in_hi[c] - in_lo[c] < 1e-6f) continue;
            float p[4][3], n[4][3] = { { 0 } }, dir[3] = { 0 };
            dir[a] = s ? 1.0f : -1.0f;
            for (int i = 0; i < 4; ++i) {
                p[i][a] = s ? hi[a] : lo[a];
                p[i][b] = (i == 1 || i == 2) ? in_hi[b] : in_lo[b];
                p[i][c] = (i >= 2) ? in_hi[c] : in_lo[c];
                n[i][a] = dir[a];
            }
            kit_poly(m, mat, (const float(*)[3])p, (const float(*)[3])n, 4, dir);
        }
    for (int a = 0; a < 3; ++a) /* edges along axis c between faces a and b */
        for (int b = a + 1; b < 3; ++b) {
            int c = 3 - a - b;
            if ((r[a] == 0.0f && r[b] == 0.0f) || in_hi[c] - in_lo[c] < 1e-6f) continue;
            for (int sa = 0; sa < 2; ++sa)
                for (int sb = 0; sb < 2; ++sb) {
                    float p[4][3], n[4][3] = { { 0 } }, dir[3] = { 0 }, na[3] = { 0 }, nb[3] = { 0 };
                    na[a] = sa ? 1.0f : -1.0f, nb[b] = sb ? 1.0f : -1.0f;
                    dir[a] = na[a], dir[b] = nb[b];
                    for (int i = 0; i < 4; ++i) {
                        bool on_a = i < 2; /* corners 0, 1 on face a's edge, 2, 3 on face b's */
                        p[i][a] = on_a ? (sa ? hi[a] : lo[a]) : (sa ? in_hi[a] : in_lo[a]);
                        p[i][b] = on_a ? (sb ? in_hi[b] : in_lo[b]) : (sb ? hi[b] : lo[b]);
                        p[i][c] = (i == 1 || i == 2) ? in_hi[c] : in_lo[c];
                        const float *nn = r[a] == 0.0f ? na : r[b] == 0.0f ? nb : on_a ? na : nb;
                        memcpy(n[i], nn, sizeof n[i]);
                    }
                    kit_poly(m, mat, (const float(*)[3])p, (const float(*)[3])n, 4, dir);
                }
        }
    int zeros = (r[0] == 0.0f) + (r[1] == 0.0f) + (r[2] == 0.0f);
    if (zeros >= 2) return;
    for (int corner = 0; corner < 8; ++corner) { /* corner triangles */
        float p[3][3], n[3][3] = { { 0 } }, dir[3];
        for (int a = 0; a < 3; ++a) dir[a] = (corner >> a) & 1 ? 1.0f : -1.0f;
        for (int f = 0; f < 3; ++f) {
            for (int a = 0; a < 3; ++a) p[f][a] = a == f ? (dir[a] > 0 ? hi[a] : lo[a]) : (dir[a] > 0 ? in_hi[a] : in_lo[a]);
            int na = zeros ? (r[0] == 0.0f ? 0 : r[1] == 0.0f ? 1 : 2) : f;
            n[f][na] = dir[na];
        }
        kit_poly(m, mat, (const float(*)[3])p, (const float(*)[3])n, 3, dir);
    }
}

static void kbox(KitMesh *m, int mat, float x0, float y0, float z0, float x1, float y1, float z1, float rx, float ry, float rz) {
    kit_box(m, mat, (const float[3]){ x0, y0, z0 }, (const float[3]){ x1, y1, z1 }, (const float[3]){ rx, ry, rz });
}

/* Twelve directions around Y (30 degrees apart), written out so no sinf is
 * involved. */
static const float ring12[12][2] = { { 1, 0 },           { 0.8660254f, 0.5f },   { 0.5f, 0.8660254f },   { 0, 1 },
                                     { -0.5f, 0.8660254f }, { -0.8660254f, 0.5f }, { -1, 0 },             { -0.8660254f, -0.5f },
                                     { -0.5f, -0.8660254f }, { 0, -1 },            { 0.5f, -0.8660254f }, { 0.8660254f, -0.5f } };

/* A surface of revolution about Y through (x, z): profile points (radius,
 * height) from top to bottom, smooth normals; `inside` faces the axis. */
static void kit_lathe(KitMesh *m, int mat, float x, float z, const float (*prof)[2], int count, bool inside) {
    for (int i = 0; i + 1 < count; ++i)
        for (int s = 0; s < 12; ++s) {
            int t = (s + 1) % 12;
            float p[4][3], n[4][3], dir[3];
            const int at[4][2] = { { i, s }, { i, t }, { i + 1, t }, { i + 1, s } };
            for (int k = 0; k < 4; ++k) {
                int j = at[k][0];
                const float *d = ring12[at[k][1]];
                p[k][0] = x + d[0] * prof[j][0], p[k][1] = prof[j][1], p[k][2] = z + d[1] * prof[j][0];
                /* the profile's normal at j: averaged over its segments */
                float nr = 0, ny = 0;
                for (int q = j - 1; q <= j; ++q) {
                    if (q < 0 || q + 1 >= count) continue;
                    float dr = prof[q + 1][0] - prof[q][0], dy = prof[q + 1][1] - prof[q][1];
                    float l = sqrtf(dr * dr + dy * dy);
                    if (l > 0) nr += -dy / l, ny += dr / l;
                }
                float l = sqrtf(nr * nr + ny * ny);
                if (l > 0) nr /= l, ny /= l;
                if (inside) nr = -nr, ny = -ny;
                n[k][0] = d[0] * nr, n[k][1] = ny, n[k][2] = d[1] * nr;
            }
            for (int a = 0; a < 3; ++a) dir[a] = n[0][a] + n[1][a] + n[2][a] + n[3][a];
            if (prof[i][0] < 1e-6f) { /* a cone tip: one triangle */
                const float tp[3][3] = { { p[0][0], p[0][1], p[0][2] }, { p[2][0], p[2][1], p[2][2] }, { p[3][0], p[3][1], p[3][2] } };
                const float tn[3][3] = { { n[0][0], n[0][1], n[0][2] }, { n[2][0], n[2][1], n[2][2] }, { n[3][0], n[3][1], n[3][2] } };
                kit_poly(m, mat, tp, tn, 3, dir);
            } else if (prof[i + 1][0] < 1e-6f) {
                kit_poly(m, mat, (const float(*)[3])p, (const float(*)[3])n, 3, dir);
            } else {
                kit_poly(m, mat, (const float(*)[3])p, (const float(*)[3])n, 4, dir);
            }
        }
}

/* -- walls -- */

#define WALL_T 0.2f      /* half thickness */
#define SKIRT_H 0.36f    /* skirting top (the floor is 0.2 thick) */
#define SKIRT_P 0.025f   /* how far skirting stands off the wall */
#define CEIL_Y 3.8f      /* the storey's ceiling (its underside) */

enum { RUN_EXT_LO = 1, RUN_EXT_HI = 2 }; /* trims wrap round the run's free ends */

/* A trim band along a run of wall, `proud` off both faces, from y0 to y1. */
static void wall_band(KitMesh *m, int mat, float x0, float z0, float x1, float z1, float y0, float y1, float proud, int ext) {
    bool along_x = x1 - x0 >= z1 - z0;
    int run = along_x ? 0 : 2, thin = along_x ? 2 : 0;
    float lo[3] = { x0, y0, z0 }, hi[3] = { x1, y1, z1 }, r[3] = { 0.01f, 0.0f, 0.01f };
    lo[thin] -= proud, hi[thin] += proud;
    if (ext & RUN_EXT_LO) lo[run] -= proud;
    if (ext & RUN_EXT_HI) hi[run] += proud;
    r[run] = 0.0f; /* joins its neighbours' band flush */
    m->detail = true;
    kit_box(m, mat, lo, hi, r);
    m->detail = false;
}

/* Which bands a wall piece's runs carry: a one-storey room's walls both,
 * a taller room's the skirting on its lowest storey and the cornice on its
 * top one (the Room tool's "wall-lower", "wall-middle", "wall-upper"). */
enum { BAND_FOOT = 1, BAND_HEAD = 2, BAND_BOTH = 3 };
static int g_bands = BAND_BOTH;

/* A straight run of wall (plaster, collides) from lo to hi, its thin axis X
 * or Z: skirting along its foot when it stands on the floor, a stepped
 * cornice under the ceiling when it reaches it (g_bands permitting). */
static void wall_run(KitMesh *m, float x0, float y0, float z0, float x1, float y1, float z1, int ext) {
    kbox(m, MAT_WALL, x0, y0, z0, x1, y1, z1, 0, 0, 0);
    if (y0 <= 0.0f && (g_bands & BAND_FOOT)) wall_band(m, MAT_TRIM, x0, z0, x1, z1, 0.0f, SKIRT_H, SKIRT_P, ext);
    if (y1 >= CEIL_Y && (g_bands & BAND_HEAD)) {
        wall_band(m, MAT_TRIM, x0, z0, x1, z1, CEIL_Y - 0.2f, CEIL_Y - 0.11f, 0.03f, ext);
        wall_band(m, MAT_TRIM, x0, z0, x1, z1, CEIL_Y - 0.11f, CEIL_Y, 0.065f, ext);
    }
}

/* Casing round an opening on both faces: two jambs and a head. */
static void casing(KitMesh *m, float half_w, float y0, float y1, float width) {
    m->detail = true;
    for (int s = -1; s <= 1; s += 2) {
        float z0 = s < 0 ? -WALL_T - 0.035f : WALL_T, z1 = s < 0 ? -WALL_T : WALL_T + 0.035f;
        kbox(m, MAT_TRIM, -half_w - width, y0, z0, -half_w, y1 + width, z1, 0.012f, 0, 0.012f);
        kbox(m, MAT_TRIM, half_w, y0, z0, half_w + width, y1 + width, z1, 0.012f, 0, 0.012f);
        kbox(m, MAT_TRIM, -half_w - width, y1, z0, half_w + width, y1 + width, z1, 0, 0.012f, 0.012f);
    }
    m->detail = false;
}

static void kit_wall(KitMesh *m) { wall_run(m, -1, 0, -WALL_T, 1, 4, WALL_T, 0); }

static void kit_wall_window(KitMesh *m) {
    wall_run(m, -1, 0, -WALL_T, 1, 1.2f, WALL_T, 0);
    wall_run(m, -1, 2.6f, -WALL_T, 1, 4, WALL_T, 0);
    wall_run(m, -1, 1.2f, -WALL_T, -0.6f, 2.6f, WALL_T, 0);
    wall_run(m, 0.6f, 1.2f, -WALL_T, 1, 2.6f, WALL_T, 0);
    casing(m, 0.6f, 1.2f, 2.6f, 0.09f);
    m->detail = true;
    kbox(m, MAT_STONE, -0.74f, 1.1f, -WALL_T - 0.09f, 0.74f, 1.2f, WALL_T + 0.09f, 0.015f, 0.015f, 0.015f); /* sill */
    /* the window's frame, mullion and transom in the wall's middle */
    kbox(m, MAT_TRIM, -0.6f, 1.2f, -0.04f, -0.54f, 2.6f, 0.04f, 0, 0, 0);
    kbox(m, MAT_TRIM, 0.54f, 1.2f, -0.04f, 0.6f, 2.6f, 0.04f, 0, 0, 0);
    kbox(m, MAT_TRIM, -0.54f, 2.54f, -0.04f, 0.54f, 2.6f, 0.04f, 0, 0, 0);
    kbox(m, MAT_TRIM, -0.54f, 1.2f, -0.04f, 0.54f, 1.26f, 0.04f, 0, 0, 0);
    kbox(m, MAT_TRIM, -0.025f, 1.26f, -0.03f, 0.025f, 2.54f, 0.03f, 0.01f, 0, 0.01f);
    kbox(m, MAT_TRIM, -0.54f, 1.96f, -0.03f, 0.54f, 2.01f, 0.03f, 0, 0.01f, 0.01f);
    m->detail = false;
}

static void kit_wall_corner(KitMesh *m) {
    wall_run(m, -WALL_T, 0, -WALL_T, 1, 4, WALL_T, RUN_EXT_LO);
    wall_run(m, -WALL_T, 0, WALL_T, WALL_T, 4, 1, 0);
}

static void kit_wall_t(KitMesh *m) {
    wall_run(m, -1, 0, -WALL_T, 1, 4, WALL_T, 0);
    wall_run(m, -WALL_T, 0, WALL_T, WALL_T, 4, 1, 0);
}

static void kit_wall_x(KitMesh *m) {
    wall_run(m, -1, 0, -WALL_T, 1, 4, WALL_T, 0);
    wall_run(m, -WALL_T, 0, -1, WALL_T, 4, -WALL_T, 0);
    wall_run(m, -WALL_T, 0, WALL_T, WALL_T, 4, 1, 0);
}

static void kit_wall_end(KitMesh *m) { wall_run(m, -WALL_T, 0, -WALL_T, 1, 4, WALL_T, RUN_EXT_LO); }

static void kit_pillar(KitMesh *m) {
    kbox(m, MAT_STONE, -0.3f, 0, -0.3f, 0.3f, 4, 0.3f, 0.03f, 0, 0.03f);
    m->detail = true;
    if (g_bands & BAND_FOOT) kbox(m, MAT_STONE, -0.37f, 0, -0.37f, 0.37f, 0.4f, 0.37f, 0.025f, 0.02f, 0.025f);
    if (g_bands & BAND_HEAD) kbox(m, MAT_STONE, -0.36f, 3.62f, -0.36f, 0.36f, 3.8f, 0.36f, 0.025f, 0.02f, 0.025f);
    m->detail = false;
}

static void kit_wall_door(KitMesh *m) {
    wall_run(m, -1, 0, -WALL_T, -0.5f, 4, WALL_T, 0);
    wall_run(m, 0.5f, 0, -WALL_T, 1, 4, WALL_T, 0);
    wall_run(m, -0.5f, 2.6f, -WALL_T, 0.5f, 4, WALL_T, 0);
    /* the threshold: the floors on either side reach 0.15 m short of the
     * door's middle line */
    kbox(m, MAT_STONE, -0.5f, 0, -0.152f, 0.5f, 0.2f, 0.152f, 0, 0, 0);
    casing(m, 0.5f, 0, 2.6f, 0.12f);
}

static void kit_ceiling(KitMesh *m) {
    kbox(m, MAT_CEILING, -1.85f, CEIL_Y, -1.85f, 1.85f, 4, 1.85f, 0, 0, 0);
    m->detail = true; /* a beam across every cell */
    kbox(m, MAT_TRIM, -1.85f, CEIL_Y - 0.28f, -0.13f, 1.85f, CEIL_Y, 0.13f, 0, 0.03f, 0.03f);
    m->detail = false;
}

/* A room's floor with its ceiling over it, 3.6 m clear: the Room tool
 * tags a one-storey room's cells "floor" only. A taller room's floor is
 * floor_open ("floor-open"), with the ceiling tile at its top. */
static void kit_floor_open(KitMesh *m) { kbox(m, MAT_FLOOR, -1.85f, 0, -1.85f, 1.85f, 0.2f, 1.85f, 0, 0, 0); }

static void kit_floor(KitMesh *m) {
    kit_floor_open(m);
    kit_ceiling(m);
}

/* A plank door: boards, two battens and an iron ring each side. */
static void kit_door(KitMesh *m) {
    m->swap_uv = true;
    kbox(m, MAT_DOOR, -0.5f, 0, -0.05f, 0.5f, 2.6f, 0.05f, 0.012f, 0.012f, 0.012f);
    m->swap_uv = false;
    m->detail = true;
    for (int s = -1; s <= 1; s += 2) {
        float z0 = s < 0 ? -0.075f : 0.05f, z1 = s < 0 ? -0.05f : 0.075f;
        kbox(m, MAT_TRIM, -0.44f, 0.35f, z0, 0.44f, 0.5f, z1, 0.01f, 0.01f, 0.008f);
        kbox(m, MAT_TRIM, -0.44f, 2.05f, z0, 0.44f, 2.2f, z1, 0.01f, 0.01f, 0.008f);
        float hz0 = s < 0 ? -0.1f : 0.075f, hz1 = s < 0 ? -0.075f : 0.1f;
        kbox(m, MAT_IRON, 0.3f, 1.0f, hz0, 0.36f, 1.12f, hz1, 0.01f, 0.01f, 0.01f);
    }
    m->detail = false;
}

/* The pushable crate: boards inside a frame, within the 1 m cube its
 * collider is. The frame is its outside, not dressing: a collider made
 * from the mesh is that cube. */
static void kit_crate(KitMesh *m) {
    kbox(m, MAT_CRATE, -0.47f, -0.47f, -0.47f, 0.47f, 0.47f, 0.47f, 0.02f, 0.02f, 0.02f);
    for (int a = 0; a < 3; ++a) /* twelve edge battens */
        for (int s = 0; s < 4; ++s) {
            float lo[3], hi[3], r[3] = { 0.01f, 0.01f, 0.01f };
            int b = (a + 1) % 3, c = (a + 2) % 3;
            lo[a] = -0.5f, hi[a] = 0.5f;
            lo[b] = s & 1 ? 0.38f : -0.5f, hi[b] = s & 1 ? 0.5f : -0.38f;
            lo[c] = s & 2 ? 0.38f : -0.5f, hi[c] = s & 2 ? 0.5f : -0.38f;
            if (a != 1) lo[a] += 0.12f, hi[a] -= 0.12f; /* the uprights run the whole height */
            kit_box(m, MAT_TRIM, lo, hi, r);
        }
}

/* A pendant lamp, its light at the origin: a chain up to the ceiling, an
 * iron cap, a warm shade open below and a glowing bulb above the light (so
 * a shadow-casting light inside isn't shut in by its own lamp). */
static void kit_lamp(KitMesh *m) {
    m->detail = true;
    kbox(m, MAT_IRON, -0.015f, 0.42f, -0.015f, 0.015f, 9.0f, 0.015f, 0.005f, 0, 0.005f);
    static const float cap[4][2] = { { 0.0f, 0.5f }, { 0.06f, 0.48f }, { 0.07f, 0.4f }, { 0.05f, 0.36f } };
    kit_lathe(m, MAT_IRON, 0, 0, cap, 4, false);
    static const float shade[5][2] = { { 0.06f, 0.37f }, { 0.12f, 0.33f }, { 0.27f, 0.16f }, { 0.34f, 0.06f }, { 0.35f, 0.03f } };
    kit_lathe(m, MAT_SHADE, 0, 0, shade, 5, false);
    static const float under[5][2] = { { 0.055f, 0.36f }, { 0.11f, 0.32f }, { 0.26f, 0.155f }, { 0.33f, 0.06f }, { 0.34f, 0.03f } };
    kit_lathe(m, MAT_GLOW, 0, 0, under, 5, true);
    static const float bulb[6][2] = { { 0.0f, 0.26f }, { 0.04f, 0.25f }, { 0.07f, 0.2f }, { 0.07f, 0.15f }, { 0.04f, 0.1f }, { 0.0f, 0.09f } };
    kit_lathe(m, MAT_GLOW, 0, 0, bulb, 6, false);
    m->detail = false;
}

/* A framed painting, its back on the wall at z = 0, facing +Z, centred
 * on the origin. */
static void painting(KitMesh *m, int canvas) {
    m->detail = true;
    kbox(m, canvas, -0.6f, -0.45f, 0.0f, 0.6f, 0.45f, 0.04f, 0, 0, 0);
    kbox(m, MAT_TRIM, -0.72f, -0.57f, 0.0f, -0.6f, 0.57f, 0.07f, 0.015f, 0, 0.015f);
    kbox(m, MAT_TRIM, 0.6f, -0.57f, 0.0f, 0.72f, 0.57f, 0.07f, 0.015f, 0, 0.015f);
    kbox(m, MAT_TRIM, -0.6f, -0.57f, 0.0f, 0.6f, -0.45f, 0.07f, 0, 0.015f, 0.015f);
    kbox(m, MAT_TRIM, -0.6f, 0.45f, 0.0f, 0.6f, 0.57f, 0.07f, 0, 0.015f, 0.015f);
    m->detail = false;
}
static void kit_painting_hills(KitMesh *m) { painting(m, MAT_HILLS); }
static void kit_painting_sea(KitMesh *m) { painting(m, MAT_SEA); }

/* A stone plinth for something to stand on, 1 m tall. */
static void kit_plinth(KitMesh *m) {
    m->detail = true;
    kbox(m, MAT_STONE, -0.32f, 0, -0.32f, 0.32f, 0.12f, 0.32f, 0.02f, 0.02f, 0.02f);
    kbox(m, MAT_STONE, -0.26f, 0.12f, -0.26f, 0.26f, 0.9f, 0.26f, 0.02f, 0, 0.02f);
    kbox(m, MAT_STONE, -0.31f, 0.9f, -0.31f, 0.31f, 1.0f, 0.31f, 0.02f, 0.02f, 0.02f);
    m->detail = false;
}

/* A wooden bench, 2 m long along X. */
static void kit_bench(KitMesh *m) {
    m->detail = true;
    kbox(m, MAT_CRATE, -1.0f, 0.42f, -0.22f, 1.0f, 0.5f, 0.22f, 0.015f, 0.015f, 0.015f);
    for (int s = -1; s <= 1; s += 2) {
        float x = 0.8f * (float)s;
        kbox(m, MAT_TRIM, x - 0.06f, 0, -0.18f, x + 0.06f, 0.42f, 0.18f, 0.012f, 0, 0.012f);
    }
    kbox(m, MAT_TRIM, -0.8f, 0.12f, -0.03f, 0.8f, 0.2f, 0.03f, 0, 0.01f, 0.01f);
    m->detail = false;
}

/* A timber-framed screen, 2 m along X, its foot on the floor at y = 0: a
 * panelled dado, a rail of spindles above it, and posts at both ends up to
 * a head beam under the ceiling (3.6 m). It divides a room into corners
 * without closing them off; screens set end to end share their posts. */
static void kit_screen(KitMesh *m) {
    const float top = CEIL_Y - 0.2f;
    m->detail = true;
    kbox(m, MAT_WALL, -1.0f, 0.0f, -0.06f, 1.0f, 0.95f, 0.06f, 0, 0, 0);
    kbox(m, MAT_TRIM, -1.0f, 0.0f, -0.085f, 1.0f, 0.16f, 0.085f, 0, 0.01f, 0.01f);   /* skirting */
    kbox(m, MAT_TRIM, -1.0f, 0.95f, -0.095f, 1.0f, 1.03f, 0.095f, 0, 0.015f, 0.015f); /* dado rail */
    kbox(m, MAT_TRIM, -1.0f, 1.78f, -0.05f, 1.0f, 1.84f, 0.05f, 0, 0.01f, 0.01f);     /* top rail */
    for (int i = 1; i < 8; ++i) { /* spindles */
        float x = -1.0f + 0.25f * (float)i;
        kbox(m, MAT_TRIM, x - 0.018f, 1.03f, -0.018f, x + 0.018f, 1.78f, 0.018f, 0.006f, 0, 0.006f);
    }
    for (int s = -1; s <= 1; s += 2) /* posts */
        kbox(m, MAT_TRIM, (float)s - 0.065f, 0.0f, -0.075f, (float)s + 0.065f, top, 0.075f, 0.012f, 0, 0.012f);
    kbox(m, MAT_TRIM, -1.0f, top - 0.26f, -0.1f, 1.0f, top, 0.1f, 0, 0.025f, 0.025f); /* head beam */
    m->detail = false;
}

/* A bookcase 2 m wide, its back on the wall at z = 0, facing +Z: four
 * shelves of books in four bindings, their widths, heights and gaps from
 * a hash (the same books every time). */
static void kit_bookcase(KitMesh *m) {
    static const int bindings[4] = { MAT_BOOK_RED, MAT_BOOK_GREEN, MAT_BOOK_BLUE, MAT_BOOK_OCHRE };
    m->detail = true;
    for (int s = -1; s <= 1; s += 2)
        kbox(m, MAT_TRIM, s < 0 ? -1.0f : 0.95f, 0.0f, 0.0f, s < 0 ? -0.95f : 1.0f, 2.26f, 0.4f, 0.008f, 0, 0.008f);
    kbox(m, MAT_TRIM, -1.03f, 2.26f, 0.0f, 1.03f, 2.34f, 0.43f, 0.01f, 0.01f, 0.01f); /* top */
    kbox(m, MAT_TRIM, -0.95f, 0.0f, 0.03f, 0.95f, 0.1f, 0.4f, 0, 0, 0.008f);           /* plinth */
    m->swap_uv = true;
    kbox(m, MAT_DOOR, -0.95f, 0.1f, 0.0f, 0.95f, 2.26f, 0.02f, 0, 0, 0); /* back boards */
    m->swap_uv = false;
    static const float shelf[4] = { 0.1f, 0.62f, 1.14f, 1.66f };
    for (int k = 0; k < 4; ++k) {
        if (k) kbox(m, MAT_TRIM, -0.95f, shelf[k] - 0.035f, 0.02f, 0.95f, shelf[k], 0.39f, 0, 0.006f, 0.006f);
        float x = -0.93f;
        for (uint32_t b = 0; x < 0.9f; ++b) {
            uint32_t h = ihash(((uint32_t)k << 8) ^ b ^ 0x626f6f6bu);
            float w = 0.03f + 0.045f * (float)(h & 0xff) / 255.0f, tall = 0.26f + 0.16f * (float)((h >> 8) & 0xff) / 255.0f;
            float deep = 0.22f + 0.08f * (float)((h >> 16) & 0xff) / 255.0f;
            if (((h >> 24) & 15) == 0) { /* a gap */
                x += 0.08f + w;
                continue;
            }
            if (x + w > 0.93f) break;
            kbox(m, bindings[(h >> 28) & 3], x, shelf[k], 0.04f, x + w, shelf[k] + tall, 0.04f + deep, 0.004f, 0.004f, 0);
            x += w + 0.002f;
        }
    }
    m->detail = false;
}

typedef struct KitPiece {
    const char *name;
    void (*build)(KitMesh *m);
    int bands;  /* 0: BAND_BOTH */
} KitPiece;

/* The storeys of a taller room's walls: the pieces again, with the bands
 * of that storey only (and their tiles, storey_tiles). */
#define STOREYS(n, f) { n "_lower", f, BAND_FOOT }, { n "_middle", f, -1 }, { n "_upper", f, BAND_HEAD }

static const KitPiece kit_pieces[] = {
    { "wall", kit_wall },     { "wall_window", kit_wall_window }, { "wall_corner", kit_wall_corner }, { "wall_t", kit_wall_t },
    { "wall_x", kit_wall_x }, { "wall_end", kit_wall_end },       { "pillar", kit_pillar },           { "wall_door", kit_wall_door },
    { "floor", kit_floor },   { "ceiling", kit_ceiling },         { "door", kit_door },               { "crate", kit_crate },
    { "lamp", kit_lamp },     { "painting_hills", kit_painting_hills }, { "painting_sea", kit_painting_sea },
    { "plinth", kit_plinth }, { "bench", kit_bench }, { "screen", kit_screen }, { "bookcase", kit_bookcase },
    STOREYS("wall", kit_wall), STOREYS("wall_window", kit_wall_window), STOREYS("wall_corner", kit_wall_corner),
    STOREYS("wall_t", kit_wall_t), STOREYS("wall_x", kit_wall_x), STOREYS("wall_end", kit_wall_end),
    STOREYS("pillar", kit_pillar), { "wall_door_lower", kit_wall_door, BAND_FOOT }, { "floor_open", kit_floor_open },
};

/* The glTF of a kit piece: one primitive per material and detail, its
 * textures (assets/kit/textures/) referenced by relative URI. */
static void kit_piece_gltf(const KitPiece *piece, KlyStrBuf *out) {
    KitMesh m = { 0 };
    g_bands = piece->bands < 0 ? 0 : piece->bands ? piece->bands : BAND_BOTH;
    piece->build(&m);
    g_bands = BAND_BOTH;
    Gltf g = { 0 };
    KlyStrBuf prims = { 0 }, mats = { 0 }, texs = { 0 }, imgs = { 0 };
    int mat_index[MAT_COUNT], tex_index[KLY_ARRAY_COUNT(textures)];
    for (int i = 0; i < MAT_COUNT; ++i) mat_index[i] = -1;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(textures); ++i) tex_index[i] = -1;
    int nmat = 0, ntex = 0, nprim = 0;
    bool emissive_ext = false;
    for (int i = 0; i < MAT_COUNT; ++i)
        for (int d = 0; d < 2; ++d) {
            KitPart *k = &m.part[i][d];
            if (!k->idx.len) continue;
            const KitMaterial *km = &kit_materials[i];
            if (mat_index[i] < 0) {
                int t = -1;
                for (size_t j = 0; km->texture && j < KLY_ARRAY_COUNT(textures); ++j)
                    if (strcmp(textures[j].name, km->texture) == 0) t = (int)j;
                if (t >= 0 && tex_index[t] < 0) {
                    tex_index[t] = ntex++;
                    kly_sb_appendf(&imgs, "%s{\"uri\": \"textures/%s.png\"}", tex_index[t] ? ", " : "", textures[t].name);
                    kly_sb_appendf(&texs, "%s{\"source\": %d}", tex_index[t] ? ", " : "", tex_index[t]);
                }
                mat_index[i] = nmat++;
                kly_sb_appendf(&mats, "%s    {\"name\": \"%s\", \"pbrMetallicRoughness\": {\"baseColorFactor\": [", nmat > 1 ? ",\n" : "",
                               km->name);
                for (int c = 0; c < 3; ++c) fmt(&mats, km->color[c]), kly_sb_append_c(&mats, ", ");
                kly_sb_append_c(&mats, "1.0]");
                if (t >= 0) kly_sb_appendf(&mats, ", \"baseColorTexture\": {\"index\": %d}", tex_index[t]);
                kly_sb_append_c(&mats, ", \"metallicFactor\": ");
                fmt(&mats, km->metallic);
                kly_sb_append_c(&mats, ", \"roughnessFactor\": ");
                fmt(&mats, km->roughness);
                kly_sb_append_c(&mats, "}");
                if (km->strength > 0) {
                    kly_sb_append_c(&mats, ", \"emissiveFactor\": [");
                    for (int c = 0; c < 3; ++c) fmt(&mats, km->emissive[c]), kly_sb_append_c(&mats, c < 2 ? ", " : "]");
                    kly_sb_append_c(&mats, ", \"extensions\": {\"KHR_materials_emissive_strength\": {\"emissiveStrength\": ");
                    fmt(&mats, km->strength);
                    kly_sb_append_c(&mats, "}}");
                    emissive_ext = true;
                }
                kly_sb_append_c(&mats, "}");
            }
            uint32_t vc = k->pos.len / 3;
            uint32_t a_p = gl_positions(&g, k->pos.data, vc), a_n = gl_floats(&g, k->nrm.data, vc, 3);
            uint32_t a_t = gl_floats(&g, k->uv.data, vc, 2);
            uint32_t a_i = gl_accessor(&g, k->idx.data, k->idx.len * 4, k->idx.len, 5125, "SCALAR", NULL);
            kly_sb_appendf(&prims, "%s{\"attributes\": {\"POSITION\": %u, \"NORMAL\": %u, \"TEXCOORD_0\": %u}, \"indices\": %u, \"material\": %d%s}",
                           nprim++ ? ", " : "", a_p, a_n, a_t, a_i, mat_index[i], d ? ", \"extras\": {\"kly_detail\": true}" : "");
        }
    kly_sb_append_c(out, "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klyto-example-jac\"},\n");
    if (emissive_ext) kly_sb_append_c(out, "  \"extensionsUsed\": [\"KHR_materials_emissive_strength\"],\n");
    kly_sb_append_c(out, "  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_appendf(out, "  \"nodes\": [{\"name\": \"%s\", \"mesh\": 0}],\n", piece->name);
    kly_sb_appendf(out, "  \"meshes\": [{\"name\": \"%s\", \"primitives\": [%s]}],\n", piece->name, kly_sb_cstr(&prims));
    kly_sb_appendf(out, "  \"materials\": [\n%s\n  ],\n", kly_sb_cstr(&mats));
    if (ntex) {
        kly_sb_appendf(out, "  \"textures\": [%s],\n", kly_sb_cstr(&texs));
        kly_sb_appendf(out, "  \"images\": [%s],\n", kly_sb_cstr(&imgs));
    }
    gl_finish(&g, out);
    kly_sb_free(&prims);
    kly_sb_free(&mats);
    kly_sb_free(&texs);
    kly_sb_free(&imgs);
    kit_mesh_free(&m);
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
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kit_pieces); ++i) {
        char rel[96], meta[160];
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf", kit_pieces[i].name);
        KlyStrBuf sb = { 0 };
        kit_piece_gltf(&kit_pieces[i], &sb);
        ok = ok && put_sb(root, rel, &sb);
        kly_sb_free(&sb);
        snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"model\" hash=0\n",
                 (unsigned long long)asset_guid(rel + strlen("assets/")));
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf.kmeta", kit_pieces[i].name);
        ok = ok && put(root, rel, meta, strlen(meta));
    }
    for (size_t i = 0; i < KLY_ARRAY_COUNT(textures); ++i) {
        char rel[96], meta[160];
        snprintf(rel, sizeof rel, "assets/kit/textures/%s.png", textures[i].name);
        ByteVec png = { 0 };
        texture_png(&textures[i], &png);
        ok = ok && put(root, rel, (const char *)png.data, png.len);
        kly_vec_free(&png);
        snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"image\" hash=0\n",
                 (unsigned long long)asset_guid(rel + strlen("assets/")));
        snprintf(rel, sizeof rel, "assets/kit/textures/%s.png.kmeta", textures[i].name);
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

/* ---- third-party art (assets/thirdparty, not committed) ----
 *
 * Models from CC0 packs dress the rooms and the Meadow. `zig build
 * example-assets -Dfetch-art` fetches the packs (build.zig.zon, art_*)
 * and kly_example_jac_install_art copies the files listed here into
 * assets/thirdparty/<pack>/ with .kmeta sidecars whose GUIDs the zones
 * name. Without them those entities have no model and draw nothing; they
 * never have colliders, so the game plays the same either way. CREDITS.md
 * (written below) credits every pack. */

typedef struct ArtPack {
    const char *dep;           /* build.zig.zon dependency */
    const char *dir;           /* under assets/thirdparty */
    const char *models;        /* the package's glTF directory */
    const char *texture;       /* the atlas every model samples */
    const char *license_file;  /* in the package */
    const char *title, *author, *url, *license, *license_url, *source;
} ArtPack;

static const ArtPack art_packs[] = {
    { "art_kaykit_furniture_bits", "kaykit_furniture", "addons/kaykit_furniture_bits/Assets/gltf", "furniturebits_texture.png",
      "addons/kaykit_furniture_bits/Assets/LICENSE.txt", "KayKit Furniture Bits 1.0", "Kay Lousberg",
      "https://kaylousberg.itch.io/furniture-bits", "CC0 1.0", "https://creativecommons.org/publicdomain/zero/1.0/",
      "https://github.com/KayKit-Game-Assets/KayKit-Furniture-Bits-1.0" },
    { "art_kaykit_medieval_hexagon", "kaykit_medieval", "addons/kaykit_medieval_hexagon_pack/Assets/gltf",
      "decoration/props/hexagons_medieval.png", "addons/kaykit_medieval_hexagon_pack/LICENSE.txt",
      "KayKit Medieval Hexagon Pack 1.0", "Kay Lousberg", "https://kaylousberg.itch.io/kaykit-medieval-hexagon", "CC0 1.0",
      "https://creativecommons.org/publicdomain/zero/1.0/", "https://github.com/KayKit-Game-Assets/KayKit-Medieval-Hexagon-Pack-1.0" },
};

enum { ART_FURNITURE, ART_MEDIEVAL };

typedef struct ArtModel {
    uint8_t pack;
    const char *src;           /* under the pack's glTF directory, no extension */
} ArtModel;

static const ArtModel art_models[] = {
    { ART_FURNITURE, "armchair_pillows" },
    { ART_FURNITURE, "couch_pillows" },
    { ART_FURNITURE, "table_low" },
    { ART_FURNITURE, "table_medium_long" },
    { ART_FURNITURE, "chair_A_wood" },
    { ART_FURNITURE, "lamp_standing" },
    { ART_FURNITURE, "lamp_table" },
    { ART_FURNITURE, "rug_oval_B" },
    { ART_FURNITURE, "rug_rectangle_stripes_A" },
    { ART_FURNITURE, "cabinet_medium_decorated" },
    { ART_FURNITURE, "cabinet_small_decorated" },
    { ART_FURNITURE, "shelf_B_large_decorated" },
    { ART_FURNITURE, "book_set" },
    { ART_FURNITURE, "cactus_medium_A" },
    { ART_FURNITURE, "cactus_small_B" },
    { ART_FURNITURE, "pictureframe_standing_A" },
    { ART_MEDIEVAL, "decoration/props/barrel" },
    { ART_MEDIEVAL, "decoration/props/crate_A_big" },
    { ART_MEDIEVAL, "decoration/props/crate_B_small" },
    { ART_MEDIEVAL, "decoration/props/sack" },
    { ART_MEDIEVAL, "decoration/props/wheelbarrow" },
    { ART_MEDIEVAL, "decoration/props/resource_lumber" },
    { ART_MEDIEVAL, "decoration/props/bucket_water" },
    { ART_MEDIEVAL, "decoration/nature/rock_single_C" },
    { ART_MEDIEVAL, "decoration/nature/rock_single_E" },
    { ART_MEDIEVAL, "decoration/nature/tree_single_B" },
    { ART_MEDIEVAL, "decoration/nature/tree_single_A_cut" },
};

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* "thirdparty/<pack>/<name>.gltf", the asset path of a pack model. */
static void art_rel(const ArtModel *m, char *out, size_t cap) {
    snprintf(out, cap, "thirdparty/%s/%s.gltf", art_packs[m->pack].dir, base_name(m->src));
}

static uint64_t art_guid(const char *name) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(art_models); ++i)
        if (strcmp(base_name(art_models[i].src), name) == 0) {
            char rel[160];
            art_rel(&art_models[i], rel, sizeof rel);
            return asset_guid(rel);
        }
    KLY_CHECK(!"art_guid: no such model");
    return 0;
}

static bool copy_file(const char *from, const char *to) {
    size_t n;
    char *d = kly_fs_read(from, &n);
    if (!d) {
        kly_log_error("example art: can't read %s", from);
        return false;
    }
    KlyStr dir = kly_path_dirname(kly_str(to));
    char *ds = kly_strndup(dir.ptr, dir.len);
    kly_fs_mkdirs(ds);
    kly_free(ds);
    bool ok = kly_fs_write(to, d, n);
    if (!ok) kly_log_error("example art: can't write %s", to);
    kly_free(d);
    return ok;
}

static bool art_meta(const char *root, const char *rel, const char *type) {
    char meta[200], path[200];
    snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"%s\" hash=0\n", (unsigned long long)asset_guid(rel), type);
    snprintf(path, sizeof path, "assets/%s.kmeta", rel);
    return put(root, path, meta, strlen(meta));
}

bool kly_example_jac_install_art(const char *root, const char *dep, const char *pkg);

/* Copies pack `dep`'s models (each glTF, its .bin and the atlas), its
 * license and the sidecars from the fetched package at `pkg` into the
 * example at `root`. */
bool kly_example_jac_install_art(const char *root, const char *dep, const char *pkg) {
    int pack = -1;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(art_packs); ++i)
        if (strcmp(art_packs[i].dep, dep) == 0) pack = (int)i;
    if (pack < 0) {
        kly_log_error("example art: unknown pack %s", dep);
        return false;
    }
    const ArtPack *p = &art_packs[pack];
    char from[1024], to[1024], rel[200];
    bool ok = true;
    snprintf(from, sizeof from, "%s/%s", pkg, p->license_file);
    snprintf(to, sizeof to, "%s/assets/thirdparty/%s/LICENSE.txt", root, p->dir);
    ok = ok && copy_file(from, to);
    snprintf(from, sizeof from, "%s/%s/%s", pkg, p->models, p->texture);
    snprintf(rel, sizeof rel, "thirdparty/%s/%s", p->dir, base_name(p->texture));
    snprintf(to, sizeof to, "%s/assets/%s", root, rel);
    ok = ok && copy_file(from, to) && art_meta(root, rel, "image");
    for (size_t i = 0; i < KLY_ARRAY_COUNT(art_models) && ok; ++i) {
        const ArtModel *m = &art_models[i];
        if (m->pack != pack) continue;
        for (int k = 0; k < 2 && ok; ++k) {
            const char *ext = k ? "bin" : "gltf";
            snprintf(from, sizeof from, "%s/%s/%s.%s", pkg, p->models, m->src, ext);
            snprintf(to, sizeof to, "%s/assets/thirdparty/%s/%s.%s", root, p->dir, base_name(m->src), ext);
            ok = copy_file(from, to);
        }
        art_rel(m, rel, sizeof rel);
        ok = ok && art_meta(root, rel, "model");
    }
    return ok;
}

/* The project's credits: the packs, and the kit the generator paints. */
static void credits_md(KlyStrBuf *sb) {
    kly_sb_append_c(sb, "# Credits\n\n"
                        "Jac's First Session is the Klytotech example project. Its architecture kit\n"
                        "(walls, floors, ceilings, doors, the crate, the lamps, the paintings and their\n"
                        "textures under `assets/kit/`) is made by its generator, `gen_jac.c`, and shares\n"
                        "Klytotech's license.\n\n"
                        "The furniture and props come from these packs, in `assets/thirdparty/`. The\n"
                        "installed editor's copy of the example has them; in a source checkout `zig build\n"
                        "example-assets -Dfetch-art` fetches them (they aren't committed), and the\n"
                        "project runs without them. Their authors ask for no attribution, and we give it\n"
                        "anyway: when you ship something made from this project, keep these credits.\n\n"
                        "| Pack | Author | License | What we use |\n"
                        "| --- | --- | --- | --- |\n");
    for (size_t i = 0; i < KLY_ARRAY_COUNT(art_packs); ++i) {
        const ArtPack *p = &art_packs[i];
        kly_sb_appendf(sb, "| [%s](%s) ([source](%s)) | %s | [%s](%s) | ", p->title, p->url, p->source, p->author, p->license,
                       p->license_url);
        bool first = true;
        for (size_t j = 0; j < KLY_ARRAY_COUNT(art_models); ++j) {
            if (art_models[j].pack != i) continue;
            kly_sb_appendf(sb, "%s`%s`", first ? "" : ", ", base_name(art_models[j].src));
            first = false;
        }
        kly_sb_append_c(sb, " |\n");
    }
}

/* ---- dressing: lamps, paintings, furniture, props ----
 *
 * Static meshes placed by hand in zone-local metres. The pieces you could
 * bump into (furniture, screens, crates, rocks) also get a static box
 * collider of their own: a second entity whose box comes from the table
 * below, not from the mesh, so the game collides the same whether the art
 * packs are fetched or not. */

#define DRESS_HALL_GUID 0x4a41430000000800ull
#define DRESS_GALLERY_GUID 0x4a41430000000900ull
#define DRESS_MEADOW_GUID 0x4a41430000000a00ull
#define DRESS_LIBRARY_GUID 0x4a41430000000b00ull
#define HALL_LAMP_GUID 0x4a41430000000700ull
#define GALLERY_LAMP_GUID 0x4a41430000000710ull

typedef struct Prop {
    const char *model;         /* kit/<model>.gltf, or a pack model's name */
    float x, y, z;
    int yaw8;                  /* eighths of a turn about +Y */
    float scale;
    float sy;                  /* height scale when not `scale` (rugs) */
} Prop;

/* Collision boxes of the props that have one, in the model's own units
 * (its bounds, measured from the meshes and kept here so they are there
 * without the packs). Rugs, books, things on tables and on walls have
 * none. */
typedef struct PropBox {
    const char *model;
    float lo[3], hi[3];
} PropBox;

static const PropBox prop_boxes[] = {
    { "armchair_pillows", { -0.9f, 0.0f, -0.75f }, { 0.9f, 1.22f, 0.85f } },
    { "couch_pillows", { -1.5f, 0.0f, -0.75f }, { 1.5f, 1.22f, 0.85f } },
    { "table_low", { -1.2f, 0.0f, -0.75f }, { 1.2f, 0.5f, 0.75f } },
    { "table_medium_long", { -1.5f, 0.0f, -1.0f }, { 1.5f, 1.0f, 1.0f } },
    { "chair_A_wood", { -0.375f, 0.0f, -0.47f }, { 0.375f, 1.26f, 0.375f } },
    { "lamp_standing", { -0.2f, 0.0f, -0.2f }, { 0.2f, 2.52f, 0.2f } }, /* the stem, not the shade */
    { "cabinet_medium_decorated", { -1.0f, 0.0f, -0.5f }, { 1.04f, 1.83f, 0.5f } },
    { "cabinet_small_decorated", { -0.54f, 0.0f, -0.5f }, { 0.5f, 1.62f, 0.6f } },
    { "barrel", { -0.1f, 0.0f, -0.1f }, { 0.1f, 0.21f, 0.1f } },
    { "crate_A_big", { -0.105f, 0.0f, -0.105f }, { 0.105f, 0.21f, 0.105f } },
    { "crate_B_small", { -0.07f, 0.0f, -0.07f }, { 0.07f, 0.14f, 0.07f } },
    { "sack", { -0.053f, 0.0f, -0.086f }, { 0.053f, 0.062f, 0.074f } },
    { "wheelbarrow", { -0.119f, 0.0f, -0.213f }, { 0.119f, 0.188f, 0.293f } },
    { "resource_lumber", { -0.345f, 0.0f, -0.164f }, { 0.341f, 0.21f, 0.167f } },
    { "bucket_water", { -0.07f, 0.0f, -0.07f }, { 0.07f, 0.105f, 0.07f } },
    { "rock_single_C", { -0.185f, 0.0f, -0.182f }, { 0.159f, 0.195f, 0.162f } },
    { "rock_single_E", { -0.255f, 0.0f, -0.185f }, { 0.233f, 0.195f, 0.163f } },
    { "tree_single_A_cut", { -0.085f, 0.0f, -0.089f }, { 0.085f, 0.228f, 0.073f } },
    /* kit pieces */
    { "screen", { -1.065f, 0.0f, -0.1f }, { 1.065f, 3.6f, 0.1f } },
    { "bench", { -1.0f, 0.0f, -0.22f }, { 1.0f, 0.5f, 0.22f } },
    { "bookcase", { -1.03f, 0.0f, 0.0f }, { 1.03f, 2.34f, 0.43f } },
    { "plinth", { -0.32f, 0.0f, -0.32f }, { 0.32f, 1.0f, 0.32f } },
    { "crate", { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } },
};

/* A prop's collider entity is its GUID plus this (props of a group are
 * fewer than 0x40, pictures start at +0x80). */
#define PROP_COLLIDER_GUID 0x40u

static const PropBox *prop_box(const char *model) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(prop_boxes); ++i)
        if (strcmp(prop_boxes[i].model, model) == 0) return &prop_boxes[i];
    return NULL;
}

static bool is_kit(const char *model) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kit_pieces); ++i)
        if (strcmp(kit_pieces[i].name, model) == 0) return true;
    return false;
}

static void props(KlyStrBuf *sb, uint64_t first_guid, const Prop *p, uint32_t n) {
    /* (0, sin(a / 2), 0, cos(a / 2)) for a = yaw8 * 45 degrees, as literals */
    static const double half[8][2] = { { 0.0, 1.0 },
                                       { 0.38268343236508977, 0.92387953251128674 },
                                       { 0.70710678118654752, 0.70710678118654752 },
                                       { 0.92387953251128674, 0.38268343236508977 },
                                       { 1.0, 0.0 },
                                       { 0.92387953251128674, -0.38268343236508977 },
                                       { 0.70710678118654752, -0.70710678118654752 },
                                       { 0.38268343236508977, -0.92387953251128674 } };
    for (uint32_t i = 0; i < n; ++i) {
        char rel[96];
        uint64_t model;
        if (is_kit(p[i].model)) {
            snprintf(rel, sizeof rel, "kit/%s.gltf", p[i].model);
            model = asset_guid(rel);
        } else {
            model = art_guid(p[i].model);
        }
        int r = ((p[i].yaw8 % 8) + 8) % 8;
        float s = p[i].scale > 0 ? p[i].scale : 1.0f, sy = p[i].sy > 0 ? p[i].sy : s;
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"%s\"\n"
                       "    KlyTransform { pos %.2f %.3f %.2f; rot 0.0 %.8f 0.0 %.8f; scale %.3f %.3f %.3f; }\n"
                       "    KlyStaticMesh asset=%llu mesh=0\n"
                       "}\n",
                       (unsigned long long)(first_guid + i), p[i].model, (double)p[i].x, (double)p[i].y, (double)p[i].z,
                       half[r][0], half[r][1], (double)s, (double)sy, (double)s, (unsigned long long)model);
        const PropBox *box = prop_box(p[i].model);
        if (!box) continue;
        /* the box's centre turned with the prop (eighths of a turn: the
         * same literals as the rotation), its size scaled with it */
        float c[3], h[3];
        for (int a = 0; a < 3; ++a) {
            float sc = a == 1 ? sy : s;
            c[a] = (box->lo[a] + box->hi[a]) * 0.5f * sc;
            h[a] = (box->hi[a] - box->lo[a]) * 0.5f * sc;
        }
        double cs = 1.0 - 2.0 * half[r][0] * half[r][0], sn = 2.0 * half[r][0] * half[r][1]; /* cos, sin of the yaw */
        double wx = (double)p[i].x + cs * (double)c[0] + sn * (double)c[2];
        double wz = (double)p[i].z - sn * (double)c[0] + cs * (double)c[2];
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"%s collider\"\n"
                       "    KlyTransform { pos %.3f %.3f %.3f; rot 0.0 %.8f 0.0 %.8f; scale 1.0 1.0 1.0; }\n"
                       "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                       "    KlyCollider type=1 { half_extents %.3f %.3f %.3f; }\n"
                       "}\n",
                       (unsigned long long)(first_guid + i + PROP_COLLIDER_GUID), p[i].model, wx, (double)(p[i].y + c[1]), wz,
                       half[r][0], half[r][1], (double)h[0], (double)h[1], (double)h[2]);
    }
}

/* A warm pendant lamp (KlyLight and kit/lamp.gltf), its light at pos. */
static void lamp_entity(KlyStrBuf *sb, uint64_t guid, const char *name, float x, float y, float z, float intensity,
                        float range, bool shadows) {
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyName name=\"%s\"\n"
                   "    KlyTransform { pos %.1f %.1f %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyLight type=0 intensity=%.1f range=%.1f shadows=%s { color 1.0 0.7 0.42; }\n"
                   "    KlyStaticMesh asset=%llu mesh=0\n"
                   "}\n",
                   (unsigned long long)guid, name, (double)x, (double)y, (double)z, (double)intensity, (double)range,
                   shadows ? "#true" : "#false", (unsigned long long)asset_guid("kit/lamp.gltf"));
}

/* The Main world's dressing is laid out in world metres over its three
 * zones (32 m apart along X; the rooms straddle their borders), and each
 * piece goes into the file of the zone it stands in. */
typedef struct Dress {
    KlyStrBuf *zone[3];
} Dress;

static int dress_zone(float x) {
    int z = (int)floorf(x / 32.0f);
    return z < 0 ? 0 : z > 2 ? 2 : z;
}

static void dress_props(Dress *d, uint64_t first_guid, const Prop *p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        int z = dress_zone(p[i].x);
        Prop q = p[i];
        q.x -= 32.0f * (float)z;
        props(d->zone[z], first_guid + i, &q, 1);
    }
}

static void dress_lamp(Dress *d, uint64_t guid, const char *name, float x, float z, float intensity, float range, bool shadows) {
    int k = dress_zone(x);
    lamp_entity(d->zone[k], guid, name, x - 32.0f * (float)k, 2.9f, z, intensity, range, shadows);
}

/* Pictures and furniture go on plain wall (no window): the solver picks
 * where windows go, so each takes the free plain wall cell nearest where
 * it is wanted. A wall is a line of cells: `along` X (a north or south
 * wall) or Z, at cell `line` across, the room on its `side` (+1: towards
 * +Z or +X). */
typedef struct Painting {
    const char *model;
    bool along_x;
    int32_t line, side;
    float want;                /* world metres along the wall */
    float y, out, scale;       /* other than a painting's: height, off the wall's face, scale */
} Painting;

static void paintings(Dress *d, uint64_t first_guid, const KlyTileGrid *g, const KlyTileset *ts, const Painting *p, uint32_t n) {
    int32_t plain = kly_tileset_find_tile(ts, "wall");
    int32_t used[64][2];
    uint32_t nused = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t want = (int32_t)floorf(p[i].want / 2.0f), best = INT32_MAX;
        for (int32_t dist = 0; dist <= 3 && best == INT32_MAX; ++dist)
            for (int s = -1; s <= 1; s += 2) {
                int32_t c = want + dist * s;
                KlyTileCell t = p[i].along_x ? kly_tile_grid_get(g, c, 0, p[i].line, KLY_TILE_LAYER_STRUCTURE)
                                             : kly_tile_grid_get(g, p[i].line, 0, c, KLY_TILE_LAYER_STRUCTURE);
                bool taken = false;
                for (uint32_t u = 0; u < nused; ++u) taken |= used[u][0] == p[i].line * 2 + p[i].side && used[u][1] == c;
                if (best == INT32_MAX && !taken && t.tile == (uint16_t)plain) best = c;
            }
        if (best == INT32_MAX) continue;
        if (nused < 64) used[nused][0] = p[i].line * 2 + p[i].side, used[nused++][1] = best;
        float along = ((float)best + 0.5f) * 2.0f, face = ((float)p[i].line + 0.5f) * 2.0f + WALL_T * (float)p[i].side;
        face += p[i].out * (float)p[i].side;
        Prop q = { p[i].model, p[i].along_x ? along : face, p[i].y > 0 ? p[i].y : 2.2f, p[i].along_x ? face : along,
                   p[i].along_x ? (p[i].side > 0 ? 0 : 4) : (p[i].side > 0 ? 2 : 6), p[i].scale > 0 ? p[i].scale : 1.2f, 0 };
        dress_props(d, first_guid + i, &q, 1);
    }
}

/* The rooms (inner wall faces, world metres; one storey, 3.6 m clear):
 *
 *   Entrance Hall  x 5.2 .. 22.8, z 5.2 .. 26.8
 *   Gallery        x 23.2 .. 44.8, z 11.2 .. 22.8 (through the hall's east wall at z = 17)
 *   passage        x 45.2 .. 60.8, z 15.2 .. 18.8
 *   Library        x 61.2 .. 78.8, z 11.2 .. 22.8
 *
 * The way through at z = 17 stays clear in every room. Pack furniture at
 * 0.85 scale (KayKit's tables are a metre high). */

/* The Entrance Hall, around what plays there (the start, the crate, the
 * greeter, the swing door, the portal facing +Z at (10, 20) and the floor
 * behind it the Meadow sees through it): a sitting room behind a screen in
 * the north-east corner, a writing corner behind another in the south, a
 * reading nook by the portal, bookcases, crates and a long rug to the
 * Gallery's door. */
static void hall_dressing(Dress *d, const KlyTileGrid *g, const KlyTileset *ts) {
    static const Prop p[] = {
        /* the sitting room */
        { "screen", 18.0f, 0.2f, 20.6f, 0, 1 },
        { "screen", 20.0f, 0.2f, 20.6f, 0, 1 },
        { "screen", 22.0f, 0.2f, 20.6f, 0, 1 },
        { "rug_oval_B", 19.5f, 0.18f, 23.8f, 0, 0.9f, 0.4f },
        { "couch_pillows", 19.5f, 0.2f, 26.05f, 4, 0.85f },
        { "armchair_pillows", 16.6f, 0.2f, 23.6f, 2, 0.85f },
        { "armchair_pillows", 22.0f, 0.2f, 23.4f, 6, 0.85f },
        { "table_low", 19.5f, 0.2f, 23.6f, 0, 0.85f },
        { "lamp_standing", 22.2f, 0.2f, 26.2f, 0, 0.85f },
        { "bookcase", 15.7f, 0.2f, 26.78f, 4, 1 },
        { "cactus_medium_A", 22.2f, 0.2f, 21.4f, 1, 0.8f },
        { "book_set", 19.4f, 0.62f, 23.6f, 1, 0.5f },
        /* the writing corner */
        { "screen", 12.6f, 0.2f, 6.2f, 2, 1 },
        { "screen", 12.6f, 0.2f, 8.2f, 2, 1 },
        { "table_medium_long", 17.0f, 0.2f, 6.05f, 0, 0.85f },
        { "lamp_table", 18.3f, 1.05f, 5.9f, 0, 0.5f },
        { "book_set", 15.9f, 1.2f, 5.9f, 1, 0.6f },
        { "chair_A_wood", 16.0f, 0.2f, 7.6f, 4, 0.85f },
        { "chair_A_wood", 18.2f, 0.2f, 7.6f, 4, 0.85f },
        { "cabinet_small_decorated", 13.6f, 0.2f, 5.7f, 0, 0.85f },
        { "cabinet_small_decorated", 21.9f, 0.2f, 5.7f, 0, 0.85f },
        { "cactus_small_B", 21.9f, 1.05f, 5.7f, 0, 0.6f },
        /* the west wall: a bookcase, crates by the swing door */
        { "bookcase", 5.22f, 0.2f, 8.6f, 2, 1 },
        { "crate", 6.0f, 0.7f, 11.0f, 0, 1 },
        { "crate", 6.1f, 0.7f, 12.05f, 0, 0.9f },
        { "crate", 6.05f, 1.66f, 11.4f, 1, 0.8f },
        { "plinth", 6.2f, 0.2f, 6.2f, 0, 1 },
        { "cactus_small_B", 6.2f, 1.2f, 6.2f, 0, 0.7f },
        /* the reading nook west of the portal */
        { "cabinet_medium_decorated", 5.65f, 0.2f, 24.0f, 2, 0.85f },
        { "shelf_B_large_decorated", 5.2f, 2.0f, 24.0f, 2, 0.85f },
        { "bench", 8.6f, 0.2f, 26.2f, 4, 1 },
        { "cactus_medium_A", 6.0f, 0.2f, 20.8f, 3, 0.8f },
        { "lamp_standing", 6.0f, 0.2f, 26.2f, 0, 0.85f },
        /* a table in the middle of the hall's south half */
        { "rug_oval_B", 18.4f, 0.18f, 12.2f, 2, 1.0f, 0.4f },
        { "table_medium_long", 18.4f, 0.2f, 12.2f, 2, 0.85f },
        { "chair_A_wood", 17.2f, 0.2f, 11.6f, 2, 0.85f },
        { "chair_A_wood", 19.6f, 0.2f, 12.8f, 6, 0.85f },
        { "lamp_table", 18.4f, 1.05f, 11.4f, 0, 0.5f },
        { "cactus_small_B", 18.5f, 1.05f, 13.0f, 0, 0.6f },
        /* the east wall, and the long rug down the middle to the Gallery's door */
        { "bench", 22.2f, 0.2f, 12.5f, 6, 1 },
        { "rug_rectangle_stripes_A", 18.0f, 0.18f, 17.0f, 2, 1.4f, 0.4f },
        { "rug_rectangle_stripes_A", 10.0f, 0.18f, 11.5f, 0, 1.2f, 0.4f },
    };
    dress_props(d, DRESS_HALL_GUID, p, KLY_ARRAY_COUNT(p));
    static const Painting art[] = {
        { "painting_hills", true, 2, 1, 17.0f },    /* over the writing table */
        { "painting_sea", true, 13, -1, 19.5f },    /* over the couch */
        { "painting_sea", false, 2, 1, 17.5f },     /* the west wall */
        { "painting_hills", false, 11, -1, 9.0f },  /* the east wall */
        { "painting_hills", true, 13, -1, 12.0f },  /* the reading nook */
    };
    paintings(d, DRESS_HALL_GUID + 0x80, g, ts, art, KLY_ARRAY_COUNT(art));
    /* warm lamps: by the crate, over the writing corner, and one in the
     * sitting room that casts shadows */
    dress_lamp(d, HALL_LAMP_GUID, "hall_lamp_0", 9.0f, 10.0f, 10.0f, 10.0f, false);
    dress_lamp(d, HALL_LAMP_GUID + 1, "hall_lamp_1", 17.0f, 9.0f, 9.0f, 9.0f, false);
    dress_lamp(d, HALL_LAMP_GUID + 2, "hall_lamp_2", 19.5f, 23.6f, 14.0f, 10.0f, true);
}

/* The Gallery: screens from both long walls make three bays a side, each
 * with a picture, a plinth and something on it; benches, a runner, three
 * lamps over the way through. */
static void gallery_dressing(Dress *d, const KlyTileGrid *g, const KlyTileset *ts) {
    static const Prop p[] = {
        { "screen", 30.5f, 0.2f, 12.2f, 2, 1 },  { "screen", 30.5f, 0.2f, 14.2f, 2, 1 },
        { "screen", 37.5f, 0.2f, 12.2f, 2, 1 },  { "screen", 37.5f, 0.2f, 14.2f, 2, 1 },
        { "screen", 30.5f, 0.2f, 19.8f, 2, 1 },  { "screen", 30.5f, 0.2f, 21.8f, 2, 1 },
        { "screen", 37.5f, 0.2f, 19.8f, 2, 1 },  { "screen", 37.5f, 0.2f, 21.8f, 2, 1 },
        { "plinth", 27.0f, 0.2f, 13.6f, 0, 1 },  { "plinth", 34.0f, 0.2f, 13.6f, 0, 1 },
        { "plinth", 41.0f, 0.2f, 13.6f, 0, 1 },  { "plinth", 27.0f, 0.2f, 20.4f, 0, 1 },
        { "plinth", 34.0f, 0.2f, 20.4f, 0, 1 },  { "plinth", 41.0f, 0.2f, 20.4f, 0, 1 },
        { "cactus_small_B", 27.0f, 1.2f, 13.6f, 0, 0.7f },
        { "pictureframe_standing_A", 34.0f, 1.2f, 13.6f, 1, 0.8f },
        { "book_set", 41.0f, 1.38f, 13.6f, 2, 0.7f },
        { "cactus_medium_A", 27.0f, 1.2f, 20.4f, 3, 0.55f },
        { "lamp_table", 34.0f, 1.2f, 20.4f, 0, 0.5f },
        { "pictureframe_standing_A", 41.0f, 1.2f, 20.4f, 5, 0.8f },
        { "bench", 27.5f, 0.2f, 15.0f, 0, 1 },   { "bench", 40.5f, 0.2f, 19.0f, 4, 1 },
        { "rug_rectangle_stripes_A", 34.0f, 0.18f, 17.0f, 2, 1.6f, 0.4f },
        { "cabinet_small_decorated", 24.0f, 0.2f, 21.8f, 2, 0.85f },
        { "lamp_standing", 24.0f, 0.2f, 12.2f, 0, 0.85f },
        { "cabinet_small_decorated", 44.1f, 0.2f, 12.6f, 6, 0.85f },
        { "cabinet_small_decorated", 44.1f, 0.2f, 21.4f, 6, 0.85f },
    };
    dress_props(d, DRESS_GALLERY_GUID, p, KLY_ARRAY_COUNT(p));
    static const Painting art[] = {
        { "painting_hills", true, 5, 1, 27.0f },  { "painting_sea", true, 5, 1, 34.0f },
        { "painting_hills", true, 5, 1, 41.0f },  { "painting_sea", true, 11, -1, 27.0f },
        { "painting_hills", true, 11, -1, 34.0f }, { "painting_sea", true, 11, -1, 41.0f },
    };
    paintings(d, DRESS_GALLERY_GUID + 0x80, g, ts, art, KLY_ARRAY_COUNT(art));
    dress_lamp(d, GALLERY_LAMP_GUID, "gallery_lamp_0", 27.0f, 17.0f, 9.0f, 9.0f, false);
    dress_lamp(d, GALLERY_LAMP_GUID + 1, "gallery_lamp_1", 34.0f, 17.0f, 9.0f, 9.0f, false);
    dress_lamp(d, GALLERY_LAMP_GUID + 2, "gallery_lamp_2", 41.0f, 17.0f, 9.0f, 9.0f, false);
}

/* The passage to the Library and the Library: bookcases on its plain
 * walls, a reading table, an armchair corner, two lamps. */
static void library_dressing(Dress *d, const KlyTileGrid *g, const KlyTileset *ts) {
    static const Prop p[] = {
        /* the passage */
        { "bench", 50.0f, 0.2f, 15.6f, 0, 1 },
        { "cactus_medium_A", 57.0f, 0.2f, 15.7f, 2, 0.8f },
        { "cactus_small_B", 47.2f, 0.2f, 18.3f, 0, 0.9f },
        { "rug_rectangle_stripes_A", 53.0f, 0.18f, 17.0f, 2, 1.5f, 0.4f },
        /* the Library */
        { "rug_oval_B", 69.0f, 0.18f, 17.0f, 0, 1.2f, 0.4f },
        { "table_medium_long", 69.0f, 0.2f, 17.0f, 2, 0.85f },
        { "chair_A_wood", 67.6f, 0.2f, 16.2f, 2, 0.85f },
        { "chair_A_wood", 70.4f, 0.2f, 17.8f, 6, 0.85f },
        { "lamp_table", 69.0f, 1.05f, 16.4f, 0, 0.5f },
        { "book_set", 69.1f, 1.2f, 17.8f, 3, 0.6f },
        { "screen", 74.6f, 0.2f, 20.8f, 2, 1 },
        { "rug_oval_B", 77.0f, 0.18f, 20.6f, 0, 0.8f, 0.4f },
        { "armchair_pillows", 77.2f, 0.2f, 21.6f, 7, 0.85f },
        { "lamp_standing", 78.2f, 0.2f, 22.3f, 0, 0.85f },
        { "plinth", 62.2f, 0.2f, 12.2f, 0, 1 },
        { "cactus_medium_A", 62.2f, 1.2f, 12.2f, 1, 0.55f },
    };
    dress_props(d, DRESS_LIBRARY_GUID, p, KLY_ARRAY_COUNT(p));
    static const Painting walls[] = {
        { "painting_hills", true, 9, -1, 49.0f },   /* the passage */
        { "painting_sea", true, 9, -1, 56.0f },
        { "painting_hills", true, 7, 1, 53.0f },
        { "bookcase", true, 11, -1, 66.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", true, 11, -1, 70.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", true, 11, -1, 72.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", true, 5, 1, 66.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", true, 5, 1, 68.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", true, 5, 1, 72.0f, 0.2f, 0.0f, 1.0f },
        { "bookcase", false, 39, -1, 14.0f, 0.2f, 0.0f, 1.0f },
        { "shelf_B_large_decorated", true, 5, 1, 76.0f, 1.9f, 0.0f, 0.85f },
        { "cabinet_medium_decorated", true, 5, 1, 76.0f, 0.2f, 0.45f, 0.85f },
        { "painting_sea", false, 30, 1, 13.0f },
        { "painting_hills", false, 39, -1, 19.0f },
    };
    paintings(d, DRESS_LIBRARY_GUID + 0x80, g, ts, walls, KLY_ARRAY_COUNT(walls));
    dress_lamp(d, GALLERY_LAMP_GUID + 3, "passage_lamp", 53.0f, 17.0f, 8.0f, 8.0f, false);
    dress_lamp(d, GALLERY_LAMP_GUID + 4, "library_lamp_0", 66.0f, 15.0f, 10.0f, 10.0f, false);
    dress_lamp(d, GALLERY_LAMP_GUID + 5, "library_lamp_1", 74.0f, 19.0f, 10.0f, 10.0f, false);
}

/* Props round the Meadow (zone 0, 0, 0): by the portal and on the pond's shore, along
 * the edges of the level ground, set on the terrain. KayKit's medieval
 * pieces are hexagon-board sized: 4.5 x makes a barrel about a metre. */
static void meadow_dressing(KlyStrBuf *sb, const KlyTerrain *t) {
    static const Prop p[] = {
        { "barrel", 35.2f, 0, 41.6f, 0, 4.5f },
        { "crate_A_big", 36.4f, 0, 40.2f, 1, 4.5f },
        { "crate_B_small", 36.0f, 0, 42.6f, 3, 4.5f },
        { "sack", 34.4f, 0, 42.8f, 2, 4.5f },
        { "bucket_water", 38.4f, 0, 47.4f, 0, 4.5f },
        { "wheelbarrow", 24.5f, 0, 40.5f, 3, 4.5f },
        { "resource_lumber", 19.5f, 0, 31.0f, 2, 4.5f },
        { "tree_single_A_cut", 17.5f, 0, 35.5f, 0, 4.5f },
        { "tree_single_A_cut", 21.0f, 0, 26.5f, 5, 4.0f },
        { "rock_single_E", 15.0f, 0, 24.0f, 1, 6.0f },
        { "rock_single_C", 44.0f, 0, 58.0f, 3, 6.0f },
        { "rock_single_C", 26.4f, 0, 54.6f, 6, 3.5f },
        { "rock_single_E", 37.8f, 0, 54.4f, 2, 3.5f },
    };
    Prop placed[KLY_ARRAY_COUNT(p)];
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(p); ++i) {
        placed[i] = p[i];
        float h = 0.0f;
        if (kly_terrain_height_at(t, (double)p[i].x, (double)p[i].z, &h)) placed[i].y = h - 0.03f;
    }
    props(sb, DRESS_MEADOW_GUID, placed, KLY_ARRAY_COUNT(placed));
}

/* ---- tilesets ---- */

/* Rooms over one storey tall (the Room tool's storey tags): every wall
 * piece once per storey with that storey's bands, a doorway for the
 * lowest one, and a floor under an open storey. Appended after the
 * built-in kit's tiles (and its tags after its tags), so one-storey rooms
 * solve exactly as before. */
static void storey_tiles(KlyStrBuf *src) {
    static const char tags[] = "\"outside\"\n";
    const char *at = strstr(kly_sb_cstr(src), tags);
    KLY_CHECK(at);
    size_t pos = (size_t)(at - kly_sb_cstr(src)) + strlen(tags) - 1;
    KlyStrBuf out = { 0 };
    kly_sb_append(&out, (KlyStr){ kly_sb_cstr(src), pos });
    kly_sb_append_c(&out, " \"wall-lower\" \"wall-middle\" \"wall-upper\" \"doorway-lower\" \"floor-open\"");
    const char *rest = kly_sb_cstr(src) + pos;
    size_t end = strlen(rest);
    while (end && rest[end - 1] != '}') end--; /* the tileset's closing brace */
    kly_sb_append(&out, (KlyStr){ rest, end - 1 });
    static const struct { const char *name, *faces, *connects; int rot; bool ext; } walls[] = {
        { "wall", "px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\"", "\"px\" \"nx\"", 2, false },
        { "wall_window", "px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\"", "\"px\" \"nx\"", 2, true },
        { "wall_corner", "px=\"W\" nx=\"S\" pz=\"W\" nz=\"S\"", "\"px\" \"pz\"", 4, false },
        { "wall_t", "px=\"W\" nx=\"W\" pz=\"W\" nz=\"S\"", "\"px\" \"nx\" \"pz\"", 4, false },
        { "wall_x", "sides=\"W\"", "\"px\" \"nx\" \"pz\" \"nz\"", 1, false },
        { "wall_end", "px=\"W\" nx=\"S\" pz=\"S\" nz=\"S\"", "\"px\"", 4, false },
        { "pillar", "sides=\"S\"", "", 1, false },
    };
    static const char *const storeys[] = { "lower", "middle", "upper" };
    for (size_t s = 0; s < KLY_ARRAY_COUNT(storeys); ++s)
        for (size_t i = 0; i < KLY_ARRAY_COUNT(walls); ++i) {
            char rot[24] = "";
            if (walls[i].rot > 1) snprintf(rot, sizeof rot, " rotations=%d", walls[i].rot);
            kly_sb_appendf(&out,
                           "    tile \"%s_%s\" mesh=\"kit/%s_%s.gltf\" weight=%d%s {\n"
                           "        faces %s top=\"v\" bottom=\"v\"\n"
                           "        tags \"wall-%s\"\n"
                           "        connects%s%s\n%s"
                           "    }\n",
                           walls[i].name, storeys[s], walls[i].name, storeys[s], walls[i].ext ? 3 : 10, rot, walls[i].faces,
                           storeys[s], walls[i].connects[0] ? " " : "", walls[i].connects,
                           walls[i].ext ? "        exterior-only\n" : "");
        }
    kly_sb_append_c(&out, "    tile \"wall_door_lower\" mesh=\"kit/wall_door_lower.gltf\" weight=10 rotations=2 {\n"
                          "        faces px=\"W\" nx=\"W\" pz=\"S\" nz=\"S\" top=\"v\" bottom=\"v\"\n"
                          "        tags \"doorway-lower\"\n"
                          "        connects \"px\" \"nx\"\n"
                          "    }\n"
                          "    tile \"floor_open\" mesh=\"kit/floor_open.gltf\" weight=10 {\n"
                          "        faces sides=\"F\" top=\"v\" bottom=\"v\"\n"
                          "        tags \"floor-open\"\n"
                          "    }\n"
                          "    tile \"door_lower\" layer=\"opening\" mesh=\"kit/door.gltf\" weight=10 rotations=2 {\n"
                          "        faces sides=\"open\" top=\"v\" bottom=\"v\"\n"
                          "        on \"structure\" \"wall_door_lower\" align=#true\n"
                          "    }\n"
                          "}\n");
    kly_sb_free(src);
    *src = out;
}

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
    storey_tiles(&src);
    KlyTilesetError err;
    bool ok = kly_tileset_parse(ts, kly_sb_str(&src), &err);
    if (!ok) kly_log_error("example: interior tileset line %u: %s", err.line, err.msg);
    kly_sb_free(&src);
    /* Every door tile brings the gameplay door: a kinematic box across the
     * doorway (the kit's door is 1 x 2.6 x 0.1 m, standing on the floor
     * tile's top at 0.2 m) that the module's door system lifts. Door tiles
     * are on the Opening layer, which gets no static collider. */
    for (int k = 0; k < 2 && ok; ++k) {
        int32_t door = kly_tileset_find_tile(ts, k ? "door_lower" : "door");
        if (door < 0) continue;
        ts->tiles.data[door].spawn = kly_strdup("spawn name=\"door\" {\n"
                                                "    offset 0.0 1.5 0.0\n"
                                                "    KlyRigidBody motion=1 friction=0.5 gravity_factor=1.0\n"
                                                "    KlyCollider type=1 {\n"
                                                "        half_extents 0.5 1.3 0.1\n"
                                                "    }\n"
                                                "    JacDoor radius=3.0 open_height=2.7 speed=2.0\n"
                                                "    SaveProfile kind=\"ZoneLocal\"\n"
                                                "}\n");
    }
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
#define SPIRIT_GUID_BASE 0x4a41430000000400ull
#define GREETER_GUID 0x4a41430000000500ull
#define SWING_DOOR_GUID 0x4a41430000000510ull
#define MAIN_CAMERA_GUID 0x4a41430000000600ull
#define PLAYER_CAMERA_GUID 0x4a41430000000601ull
#define INTRO_CAMERA_GUID 0x4a41430000000602ull
#define INTRO_DIRECTOR_GUID 0x4a41430000000603ull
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
    KlyGraphId rate = sgn(s, g, "param.float", 0, 360);
    sgs(s, g, rate, "name", "pulse_rate");
    sgf(s, g, rate, "value", 2.0f);
    sgf(s, g, rate, "max", 10);
    KlyGraphId time = sgn(s, g, "input.time", 0, 150);
    KlyGraphId inst = sgn(s, g, KLY_GRAPH_NODE_SUBGRAPH, 200, 220);
    s->ok = s->ok && kly_graph_set_props(g, inst, &(KlyGraphSubgraphRef){ sid });
    sgl(s, g, time, "time", inst, "t");
    sgl(s, g, rate, "out", inst, "rate");
    KlyGraphId bands = sgn(s, g, "custom.slang", 200, 480);
    sgs(s, g, bands, "inputs", "float3 pos, float t");
    sgs(s, g, bands, "outputs", "float bands");
    sgs(s, g, bands, "code", "// bright bands climbing the frame (object-space height, metres)\n"
                             "float f = frac(pos.y * 1.2 - t * 0.5);\n"
                             "bands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));");
    KlyGraphId pos = sgn(s, g, "input.position", 0, 520);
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
        /* its water: a 14 x 14 m water volume whose surface is at
         * y = -0.2, down to the basin's floor outdoor_shape digs (the
         * ground round the basin hides the rest of the box): murky
         * green-brown, a thin line of foam where it meets the bank */
        kly_sb_appendf(sb,
                       "entity %llu {\n"
                       "    KlyName name=\"pond_water\"\n"
                       "    KlyTransform { pos 32.0 -0.95 52.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                       "    KlyWater clarity=1.5 shore_foam=0.12 ripples=0.35 {\n"
                       "        half_extents 7.0 0.75 7.0\n"
                       "        shallow_color 0.16 0.24 0.12\n"
                       "        deep_color 0.012 0.03 0.022\n"
                       "    }\n"
                       "}\n",
                       (unsigned long long)POND_WATER_GUID);
    }
}

/* Writes a zone file: hand-written entities, then the zone's tiles with
 * the rooms behind them (the editor's Build panel writes the same: an
 * intent node only for a zone that holds some, kly/tilebuild.h). */
static bool write_zone(const char *root, KlyWorld *w, KlyZoneKey key, const char *entities, const KlyTileBuild *b,
                       const int32_t per[3]) {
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
    KlyKdlNode *t = kly_tile_build_section_write_kdl(b, &s, &doc, sec);
    for (KlyKdlNode *prev = NULL, *c = t->first_child; c; prev = c, c = c->next) {
        if (strcmp(c->name, "intent") != 0 || c->first_child) continue;
        if (prev) prev->next = c->next;
        else t->first_child = c->next;
        if (t->last_child == c) t->last_child = prev;
        t->child_count--;
        break;
    }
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
    e.exposure = 1.0f; /* auto exposure meters the scene, not the sky */
    if (outside) { /* a light haze over the hills */
        e.fog = (KlyRenderFog){ .density = 0.002f, .height_falloff = 0.05f, .base_height = 0.0f, .anisotropy = 0.6f,
                                .distance = 160.0f };
    }
    kly_environment_write(&e, kly_world_extras(w), NULL);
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

/* Steps 5 and 6 on a build: the rooms, one storey (3.6 m clear) each,
 * with the doors that join them: the Entrance Hall, the Gallery through
 * its east wall, a passage and the Library. Each is one drag of the Build
 * panel's Room tool (Room height 1), solved as the editor solves it after
 * the drag, so the editor makes these tiles again from the same drags. */
static bool example_rooms(KlyTileBuild *b) {
    static const KlyCellBox rooms[] = {
        { { 2, 0, 2 }, { 12, 1, 14 } },  /* Entrance Hall */
        { { 11, 0, 5 }, { 23, 1, 12 } }, /* Gallery */
        { { 22, 0, 7 }, { 31, 1, 10 } }, /* the passage */
        { { 30, 0, 5 }, { 40, 1, 12 } }, /* Library */
    };
    bool ok = true;
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(rooms); ++i) {
        ok &= kly_tile_room_add(b, rooms[i], NULL) != 0;
        ok &= kly_tile_build_solve(b, NULL);
    }
    return ok && kly_tile_room_doors(b, NULL) >= 3 && kly_tile_room_unreachable(b) == 0;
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
    /* solved with the world's seed, as the editor's Build panel solves */
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = kly_world_seed(w) });
    ok = ok && example_rooms(b);
    if (!ok) kly_log_error("example: the rooms did not solve");
    int32_t per[3] = { 16, 4, 16 };
    KlyStrBuf zones[3] = { { 0 } };
    Dress dress = { { &zones[0], &zones[1], &zones[2] } };
    if (ok) hall_dressing(&dress, g, &ts), gallery_dressing(&dress, g, &ts), library_dressing(&dress, g, &ts);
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
        if (i == 0) animated_entities(&e), cine_entities(&e);
        kly_sb_append(&e, kly_sb_str(&zones[i]));
        ok = write_zone(root, w, keys[i], kly_sb_cstr(&e), b, per);
        kly_sb_free(&e);
    }
    for (int i = 0; i < 3; ++i) kly_sb_free(&zones[i]);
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

/* Types that aren't grass or flowers keep 6 m clear of the plants placed
 * by hand (KlyFoliageType.clearance), so Scatter doesn't crowd the groves. */
static KlyFoliageType foliage(const char *name, KlyFoliageShape shape, uint32_t layer_index, float density, float max_slope,
                              float min_height, float size, float r, float g, float b, bool hlod) {
    KlyFoliageType f = { .layer = layer_index, .density = density, .max_slope_deg = max_slope, .min_height = min_height,
                         .max_height = 96.0f, .min_scale = 0.75f, .max_scale = 1.3f, .size = size, .shape = (uint32_t)shape,
                         .color = { r, g, b, 1.0f }, .hlod = hlod,
                         .clearance = shape == KLY_FOLIAGE_GRASS || shape == KLY_FOLIAGE_FLOWER || shape == KLY_FOLIAGE_REED ? 0.0f : 6.0f };
    snprintf(f.name, sizeof f.name, "%s", name);
    return f;
}

#define DRY (-0.1f)

static KlyTerrainSettings outdoor_settings(void) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 65; /* 1 m samples over 64 m cells */
    s.height_min = -32.0f;
    s.height_max = 96.0f;
    s.layer_count = 5;
    /* painterly styles tinted by the colours (kly/procgen.h) */
    s.layers[0] = layer("grass", 0.22f, 0.40f, 0.11f, 0.35f, KLY_TERRAIN_STYLE_GRASS);
    s.layers[1] = layer("dirt", 0.40f, 0.30f, 0.18f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    s.layers[2] = layer("rock", 0.45f, 0.44f, 0.42f, 0.50f, KLY_TERRAIN_STYLE_ROCK);
    s.layers[3] = layer("meadow", 0.36f, 0.47f, 0.15f, 0.40f, KLY_TERRAIN_STYLE_GRASS);
    s.layers[4] = layer("mud", 0.33f, 0.2f, 0.09f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    /* the built-in procedural plants (DRY: only reeds and marigolds grow
     * below the pond's water, at -0.2 m): grass clumps, flowers, bushes,
     * pines and spruces on the hills, a few oaks, birches and small round
     * trees, boulders on the rock; trees from young to mature */
    s.foliage_count = 8;
    s.foliage[0] = foliage("tuft", KLY_FOLIAGE_GRASS, 0, 0.3f, 30, DRY, 0.55f, 0.27f, 0.50f, 0.13f, false);
    s.foliage[1] = foliage("flower", KLY_FOLIAGE_FLOWER, 3, 0.2f, 25, DRY, 0.5f, 0.95f, 0.78f, 0.22f, false);
    s.foliage[2] = foliage("bush", KLY_FOLIAGE_BUSH, 0, 0.002f, 25, DRY, 1.3f, 0.20f, 0.40f, 0.13f, true);
    s.foliage[3] = foliage("pine", KLY_FOLIAGE_PINE, 0, 0.0009f, 35, 5, 10.0f, 0.12f, 0.27f, 0.12f, true);
    s.foliage[3].min_scale = 0.5f, s.foliage[3].max_scale = 1.2f;
    s.foliage[4] = foliage("boulder", KLY_FOLIAGE_ROCK, 2, 0.004f, 60, DRY, 1.2f, 0.52f, 0.50f, 0.47f, true);
    s.foliage[5] = foliage("oak", KLY_FOLIAGE_TREE, 0, 0.0007f, 25, 2, 8.5f, 0.22f, 0.42f, 0.12f, true);
    s.foliage[5].min_scale = 0.55f, s.foliage[5].max_scale = 1.25f;
    s.foliage[6] = foliage("meadow grass", KLY_FOLIAGE_GRASS, 3, 0.4f, 25, DRY, 0.45f, 0.36f, 0.54f, 0.14f, false);
    s.foliage[7] = foliage("bluebell", KLY_FOLIAGE_FLOWER, 3, 0.08f, 25, DRY, 0.4f, 0.45f, 0.48f, 0.95f, false);
    /* spruces higher up among the pines */
    s.foliage_count = 10;
    s.foliage[8] = foliage("spruce", KLY_FOLIAGE_SPRUCE, 0, 0.0006f, 30, 8, 11.0f, 0.09f, 0.22f, 0.13f, true);
    s.foliage[8].min_scale = 0.5f, s.foliage[8].max_scale = 1.2f;
    /* model foliage from the art packs (KlyFoliageType.mesh): KayKit's
     * stones on the rock; their size multiplies the hexagon-board-sized
     * models. Without the packs (zig build example-assets -Dfetch-art)
     * this type draws nothing. */
    s.foliage[9] = foliage("kaykit stone", KLY_FOLIAGE_ROCK, 2, 0.002f, 60, DRY, 6.0f, 1, 1, 1, true);
    s.foliage[9].mesh = art_guid("rock_single_E");
    /* the pond: reeds in its shallows and on the wet bank below the
     * meadow's level, marsh marigolds among them */
    s.foliage_count = 12;
    s.foliage[10] = foliage("reed", KLY_FOLIAGE_REED, 4, 1.4f, 40, -0.5f, 1.2f, 0.36f, 0.43f, 0.15f, false);
    s.foliage[10].max_height = -0.04f;
    s.foliage[10].min_scale = 0.6f;
    s.foliage[11] = foliage("marsh marigold", KLY_FOLIAGE_FLOWER, 4, 0.12f, 40, -0.2f, 0.4f, 0.98f, 0.8f, 0.12f, false);
    s.foliage[11].max_height = 0.02f;
    /* lighter broadleaves on the lower meadow: birches and small round
     * trees (planted in the Meadow's groves too), the odd dead tree */
    s.foliage_count = 15;
    s.foliage[12] = foliage("birch", KLY_FOLIAGE_BIRCH, 0, 0.00025f, 25, 1, 10.0f, 0.36f, 0.54f, 0.16f, true);
    s.foliage[12].min_scale = 0.6f, s.foliage[12].max_scale = 1.2f;
    s.foliage[13] = foliage("hawthorn", KLY_FOLIAGE_ROUND_TREE, 0, 0.00025f, 25, 1, 5.0f, 0.25f, 0.44f, 0.12f, true);
    s.foliage[13].min_scale = 0.6f, s.foliage[13].max_scale = 1.2f;
    s.foliage[14] = foliage("snag", KLY_FOLIAGE_DEAD_TREE, 0, 0.00008f, 30, 3, 7.0f, 0.4f, 0.36f, 0.3f, true);
    s.foliage[14].min_scale = 0.7f, s.foliage[14].max_scale = 1.1f;
    return s;
}

static double smooth01(double e0, double e1, double x) {
    double u = (x - e0) / (e1 - e0);
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3 - 2 * u);
}

/* The pond's hollows: centre x, z, radius, depth at the centre
 * (zone-local metres in the Meadow; smooth, so the water's edge is at
 * about two thirds of the radius). */
static const double pond_lobes[][4] = {
    { 32.0, 52.0, 6.2, 1.0 }, { 29.0, 54.2, 4.4, 0.7 }, { 35.0, 50.2, 4.4, 0.75 },
    { 33.6, 55.8, 3.8, 0.6 }, { 29.8, 49.6, 3.6, 0.55 },
};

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
    /* the pond: a basin of overlapping round hollows (an irregular shore
     * where the water, at y = -0.2, meets it) round the death trigger, the
     * deepest hollow at each sample, with a muddy bank; the side facing the
     * portal, where Jac walks in, stays grassy */
    for (int64_t gz = 40; gz <= 64; ++gz)
        for (int64_t gx = 20; gx <= 44; ++gx) {
            double deep = 0.0;
            for (size_t i = 0; i < KLY_ARRAY_COUNT(pond_lobes); ++i) {
                double dx = (double)gx - pond_lobes[i][0], dz = (double)gz - pond_lobes[i][1];
                double d = sqrt(dx * dx + dz * dz) / pond_lobes[i][2];
                if (d < 1.0) deep = fmax(deep, pond_lobes[i][3] * (1.0 - d * d * (3.0 - 2.0 * d)));
            }
            if (deep > 0.0) kly_terrain_set_height(t, gx, gz, -deep);
        }
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 6.5f,
                                             .strength = 1, .hardness = 0.65f, .layer = 4 },
                      32, 52.5, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 8.0f,
                                             .strength = 0.6f, .hardness = 0.3f, .layer = 4 },
                      31.5, 53.0, NULL);
    static const double grassy[][3] = { { 31.5, 46.8, 2.6 }, { 35.4, 47.6, 1.6 }, { 26.8, 51.6, 1.4 } };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(grassy); ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH,
                                                 .radius = (float)grassy[i][2], .strength = 0.9f, .hardness = 0.4f, .layer = 3 },
                          grassy[i][0], grassy[i][1], NULL);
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

/* Foliage types of outdoor_settings placed by hand below. */
enum {
    PLANT_BUSH = 2, PLANT_PINE = 3, PLANT_BOULDER = 4, PLANT_OAK = 5, PLANT_SPRUCE = 8, PLANT_REED = 10, PLANT_MARIGOLD = 11,
    PLANT_BIRCH = 12, PLANT_HAWTHORN = 13,
};

typedef struct Planting {
    uint32_t type;
    float x, z, yaw, scale, sink; /* zone-local metres, radians; sink: below the ground */
} Planting;

/* Groves that frame the Meadow's views (a copse west of the pond, oaks
 * and a pine behind the portal, oaks and bushes on the rise to the
 * north-east, a tall oak against the evening sun) and stones round the
 * pond's shore. */
static const Planting meadow_plants[] = {
    /* the copse west of the pond: oaks, a birch at its edge, a young oak,
     * hawthorns and bushes under them */
    { PLANT_OAK, 21.5f, 55.0f, 0.4f, 1.05f, 0 },      { PLANT_OAK, 17.5f, 50.0f, 2.1f, 0.95f, 0 },
    { PLANT_BIRCH, 24.5f, 60.5f, 4.0f, 1.0f, 0 },     { PLANT_OAK, 19.5f, 61.0f, 1.2f, 0.6f, 0 },
    { PLANT_HAWTHORN, 24.6f, 52.6f, 1.0f, 0.95f, 0 }, { PLANT_BUSH, 20.0f, 58.0f, 2.5f, 0.9f, 0 },
    { PLANT_BUSH, 25.2f, 57.6f, 5.0f, 0.8f, 0 },      { PLANT_BUSH, 17.0f, 54.0f, 3.3f, 1.0f, 0 },
    /* behind the portal: an oak, a pair of birches, a spruce, hawthorns */
    { PLANT_OAK, 39.0f, 32.5f, 1.3f, 1.0f, 0 },       { PLANT_BIRCH, 43.0f, 36.0f, 3.6f, 0.95f, 0 },
    { PLANT_BIRCH, 44.8f, 34.2f, 0.4f, 0.75f, 0 },    { PLANT_SPRUCE, 46.5f, 30.0f, 0.7f, 0.85f, 0 },
    { PLANT_HAWTHORN, 37.2f, 36.6f, 0.2f, 0.85f, 0 }, { PLANT_BUSH, 40.8f, 38.4f, 2.9f, 0.85f, 0 },
    { PLANT_BUSH, 41.0f, 44.5f, 4.4f, 0.9f, 0 },      { PLANT_BUSH, 43.4f, 47.2f, 1.7f, 0.75f, 0 },
    /* a grove on the rise to the north-east: oaks, a pine and a spruce
     * behind them, a young pine, hawthorns and bushes in front */
    { PLANT_OAK, 50.0f, 14.0f, 5.2f, 1.1f, 0 },       { PLANT_OAK, 55.5f, 19.5f, 0.9f, 0.85f, 0 },
    { PLANT_PINE, 57.5f, 10.0f, 2.0f, 0.95f, 0 },     { PLANT_SPRUCE, 53.0f, 8.5f, 4.1f, 1.0f, 0 },
    { PLANT_PINE, 59.5f, 15.0f, 1.1f, 0.55f, 0 },     { PLANT_HAWTHORN, 46.0f, 19.5f, 2.2f, 1.0f, 0 },
    { PLANT_BUSH, 48.6f, 17.2f, 4.8f, 0.8f, 0 },      { PLANT_BUSH, 52.5f, 21.5f, 0.6f, 0.9f, 0 },
    { PLANT_BUSH, 44.5f, 16.5f, 3.1f, 0.7f, 0 },
    /* west, beside the evening sun: an oak, a pine, birches */
    { PLANT_OAK, 17.5f, 23.5f, 2.7f, 1.15f, 0 },      { PLANT_PINE, 15.5f, 28.0f, 1.5f, 1.0f, 0 },
    { PLANT_BIRCH, 12.0f, 31.0f, 0.3f, 1.05f, 0 },    { PLANT_BIRCH, 13.5f, 45.5f, 5.1f, 0.9f, 0 },
    { PLANT_HAWTHORN, 25.5f, 36.0f, 3.9f, 0.9f, 0 },
    /* stones on the pond's shore */
    { PLANT_BOULDER, 36.9f, 52.8f, 0.3f, 0.45f, 0.1f }, { PLANT_BOULDER, 37.3f, 51.4f, 1.9f, 0.3f, 0.06f },
    { PLANT_BOULDER, 27.0f, 55.8f, 4.1f, 0.5f, 0.1f },  { PLANT_BOULDER, 28.1f, 56.9f, 2.2f, 0.3f, 0.06f },
    { PLANT_BOULDER, 33.8f, 58.3f, 5.5f, 0.4f, 0.1f },  { PLANT_BOULDER, 35.9f, 56.1f, 0.8f, 0.35f, 0.08f },
    { PLANT_BOULDER, 26.3f, 52.4f, 3.0f, 0.3f, 0.06f }, { PLANT_BOULDER, 28.8f, 47.9f, 1.2f, 0.35f, 0.08f },
};

/* The Meadow's plantings, pinned (KlyFoliageInstance.pinned) before it is
 * scattered: Scatter keeps them, and the clearance of the trees, bushes
 * and rocks keeps scattered ones from crowding them, so rescattering in
 * the editor gives the same Meadow. */
static void meadow_plantings(KlyTerrain *t, KlyZoneKey zone) {
    KlyFoliageVec all = { 0 };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(meadow_plants); ++i) {
        const Planting *p = &meadow_plants[i];
        float h;
        if (!kly_terrain_height_at(t, (double)p->x, (double)p->z, &h)) continue;
        KlyFoliageInstance fi = { kly_v3(p->x, h - p->sink, p->z), p->yaw, p->scale, p->type, true };
        kly_vec_push(&all, fi);
    }
    kly_terrain_set_foliage(t, zone, all.data, all.len);
    kly_vec_free(&all);
}

/* A zone file of the Outdoors world: its foliage section. */
static bool write_outdoor_zone(const char *root, KlyWorld *w, KlyZoneKey key, const KlyTerrain *t) {
    KlyIVec3 a = kly_world_zone_anchor(w, key);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(a, id, sizeof id);
    KlyStrBuf text = { 0 };
    kly_sb_appendf(&text, "zone \"%s\" world=\"%s\"\n", id, kly_world_key(w));
    story_entities(w, key, &text); /* the Meadow's portal and the death trigger */
    if (a.x == 0 && a.y == 0 && a.z == 0) meadow_dressing(&text, t);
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
            if (keys[i] == kly_world_zone_at_cell(w, kly_iv3(0, 0, 0))) meadow_plantings(t, keys[i]);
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
    "    text \"Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md\" id=\"credits\" font-size=11 "
    "color=\"#e8e0d0b0\"\n"
    "}\n";

/* Jac as the creator saves them: a .kchar of parameters (no meshes). */
static void jac_character(KlyStrBuf *out) {
    KlyCharacter c;
    kly_char_init(&c);
    c.seed = 0x4a4143;
    c.shape.presentation = 0.25f;
    c.shape.height = 1.65f;
    c.shape.muscle = 0.4f;
    c.shape.shoulder_width = 0.1f;
    c.shape.hip_width = -0.3f;
    c.shape.leg_length = 0.2f;
    c.shape.arm_length = 0.15f;
    c.shape.neck_length = 0.35f;
    c.shape.neck_width = -0.2f;
    c.shape.fat_hips = -0.2f;
    c.shape.fat_thighs = -0.3f;
    c.shape.fat_face = 0.3f;
    c.shape.face_width = 0.25f;
    c.shape.face_breadth = 0.4f;
    c.shape.midface_projection = -0.3f;
    c.shape.eye_size = 0.8f;
    c.shape.eye_spacing = 0.3f;
    c.shape.nose_width = 0.5f;
    c.shape.nose_bridge = 0.2f;
    c.shape.mouth_width = -0.2f;
    c.shape.lip_upper = -0.3f;
    c.shape.lip_lower = -0.2f;
    c.shape.chin_length = 0.2f;
    c.shape.chin_width = 0.3f;
    c.eyes.gaze = 0.15f;
    c.skin.tone = 0.62f;
    c.skin.undertone = KLY_CHAR_UNDERTONE_WARM;
    c.skin.freckles = 0.25f;
    c.hair.style = KLY_CHAR_HAIR_CURLY;
    c.hair.length = 0.3f;
    c.hair.volume = 0.35f;
    c.hair.fringe = 0.0f;
    c.hair.brows = 0.3f;
    c.hair.melanin = 0.95f;
    c.hair.redness = 0.1f;
    /* colours as the Character panel shows them (0 to 255): the values
     * the walkthrough has the reader type, exactly */
    c.eyes.iris = kly_v3(92.0f / 255.0f, 61.0f / 255.0f, 31.0f / 255.0f);
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(56.0f / 255.0f, 115.0f / 255.0f, 158.0f / 255.0f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(64.0f / 255.0f, 56.0f / 255.0f, 51.0f / 255.0f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_SHOES, kly_v3(217.0f / 255.0f, 209.0f / 255.0f, 191.0f / 255.0f));
    kly_char_write_kdl(&c, out);
    kly_char_fini(&c);
}

static bool story_files(const char *root, KlyProject *p) {
    link_portals(p);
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
    "action \"look_x\" kind=\"axis\" clamp=#false {\n    mouse-axis \"x\" scale=0.1\n    gamepad-axis \"right_x\" deadzone=0.2\n}\n"
    "action \"look_y\" kind=\"axis\" clamp=#false {\n    mouse-axis \"y\" scale=-0.1\n    gamepad-axis \"right_y\" scale=-1.0 deadzone=0.2\n}\n";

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
    static const char ignore[] = ".klyto/\nsettings.user\nassets/thirdparty/\n";
    ok = ok && put(root, ".gitignore", ignore, strlen(ignore));
    KlyStrBuf credits = { 0 };
    credits_md(&credits);
    ok = ok && put_sb(root, "CREDITS.md", &credits);
    kly_sb_free(&credits);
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
