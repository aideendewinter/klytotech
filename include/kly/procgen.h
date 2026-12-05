/* Klytotech — procedural generation: deterministic noise, painterly
 * textures and nature meshes (the engine's default art).
 *
 * The look is stylized and painterly: soft gradients, darkened edges and
 * short hand-painted strokes on the textures, rounded shapes with smooth
 * normals on the meshes. Terrain draws its foliage shapes (grass clumps,
 * flowers, bushes, trees, pines, rocks) and its layer styles from here.
 *
 * Key rules:
 * - Pure functions. Every result depends only on its parameters and seed:
 *   the same call gives the same bytes on every run, and texture
 *   generation gives the same bytes with or without a job system and with
 *   any number of workers (rows are split into fixed chunks, each writing
 *   only its own rows).
 * - Presentation only. Generators use float maths (sin, cos, pow from the
 *   platform's libm), so bytes may differ between platforms; nothing here
 *   is simulation state.
 * - Textures are RGBA8. Colour textures of foliage and terrain are tint
 *   multipliers rather than colours: linear RGB stored halved (128 = x1),
 *   so one texture serves every tint (a foliage type's colour, a terrain
 *   layer's colour); alpha is coverage for cut-out cards (and the mips keep
 *   the coverage of level 0 at the cut-off). Normal maps store a
 *   tangent-space normal as xyz * 0.5 + 0.5 (x along u, y along v).
 * - Meshes are unit sized: plants stand on the origin with height 1, rocks
 *   are about 1 across. Each vertex names its surface (KlyProcSlot: which
 *   texture and colour), its wind weight and baked occlusion. */
#ifndef KLY_PROCGEN_H
#define KLY_PROCGEN_H

#include "base.h"
#include "job.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

/* ---- noise ------------------------------------------------------------------- */

/* A 32-bit integer hash of a lattice point and a seed. */
uint32_t kly_procgen_hash(int32_t x, int32_t y, int32_t z, uint32_t seed);
/* [0, 1) from a hash. */
static inline float kly_procgen_unit(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }
/* Smooth value noise in [0, 1]. period > 0 repeats every `period` cells in
 * x and y (seamless tiles); 0 = no repeat. */
float kly_procgen_noise2(float x, float y, uint32_t period, uint32_t seed);
/* Octaves of noise2 (each twice the frequency, half the amplitude) in [0, 1];
 * period is the first octave's (doubled for each one after). */
float kly_procgen_fbm2(float x, float y, uint32_t period, uint32_t octaves, uint32_t seed);
float kly_procgen_noise3(KlyVec3 p, uint32_t seed);
float kly_procgen_fbm3(KlyVec3 p, uint32_t octaves, uint32_t seed);

/* ---- images ------------------------------------------------------------------ */

#define KLY_PROCGEN_MAX_MIPS 16u

typedef struct KlyProcImage {
    uint32_t width, height, mip_count;
    bool srgb;                /* colour sampled as sRGB; false = linear data */
    uint8_t *pixels;          /* RGBA8, every level one after another */
    size_t offset[KLY_PROCGEN_MAX_MIPS]; /* byte offset of each level */
    size_t size;              /* bytes of all levels */
} KlyProcImage;

/* Allocates level 0 (zeroed), no mips. */
void kly_procgen_image_init(KlyProcImage *im, uint32_t width, uint32_t height, bool srgb);
void kly_procgen_image_free(KlyProcImage *im);
/* Halves an RGBA8 image with a box filter (odd sizes repeat their last
 * row or column), the filter image cooking uses for mips. */
void kly_procgen_halve_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst, uint32_t dw, uint32_t dh);
/* Builds the full mip chain from level 0. alpha_cutoff > 0: each level's
 * alpha is rescaled so the share of texels at or above the cut-off stays
 * level 0's (cut-out foliage keeps its coverage in the distance). */
void kly_procgen_image_mips(KlyProcImage *im, float alpha_cutoff);
/* Hash of the size and every level's bytes. */
uint64_t kly_procgen_image_hash(const KlyProcImage *im);

/* ---- painterly textures --------------------------------------------------------- */

typedef enum KlyProcTexture {
    KLY_PROC_TEX_BLADE,       /* one grass blade, u across, v root to tip; cut-out */
    KLY_PROC_TEX_FLOWER,      /* a flower head seen from above, petals round a dotted centre; cut-out */
    KLY_PROC_TEX_LEAVES,      /* a spray of broad leaves; cut-out, colour behind the leaves too */
    KLY_PROC_TEX_NEEDLES,     /* a pine spray; cut-out, colour behind too */
    KLY_PROC_TEX_BARK,        /* tiles: furrowed bark, u round the trunk, v up */
    KLY_PROC_TEX_STONE,       /* tiles: painted stone with soft blotches and cracks */
    KLY_PROC_TEX_GROUND_GRASS,/* terrain layer styles: tile, have normal maps */
    KLY_PROC_TEX_GROUND_DIRT,
    KLY_PROC_TEX_GROUND_ROCK,
    KLY_PROC_TEX_GROUND_SAND,
    KLY_PROC_TEX_BIRCH_BARK,  /* tiles: pale bark with dark lenticels and patches */
    KLY_PROC_TEX_COUNT,
} KlyProcTexture;

/* Alpha cut-off the cut-out textures' mips keep their coverage at. */
#define KLY_PROCGEN_ALPHA_CUTOFF 0.5f

/* Generates a texture (tint multipliers and coverage, or with `normal_map`
 * its normal map; only the ground styles, barks and stone have one) at
 * size x size with every mip. Rows run on `jobs` when given (NULL = the
 * calling thread): the same bytes either way. False for a normal map of a
 * texture without one or a size that isn't a power of two in [16, 4096]. */
bool kly_procgen_texture(KlyProcTexture which, uint32_t size, uint32_t seed, bool normal_map, KlyJobSystem *jobs,
                         KlyProcImage *out);
const char *kly_procgen_texture_name(KlyProcTexture which);

/* ---- nature meshes ------------------------------------------------------------------- */

/* The surface a vertex belongs to: its texture and colour. */
typedef enum KlyProcSlot {
    KLY_PROC_SLOT_BLADE,      /* grass blade (BLADE), the plant's colour; cut-out */
    KLY_PROC_SLOT_STEM,       /* stems and leaves of flowers (BLADE), the stem colour; cut-out */
    KLY_PROC_SLOT_PETAL,      /* petals (FLOWER), the plant's colour; cut-out */
    KLY_PROC_SLOT_FLOWER_CENTRE, /* the centre of a flower head (FLOWER), a warm yellow; cut-out */
    KLY_PROC_SLOT_LEAF_CARD,  /* leaf sprays round a canopy (LEAVES), the plant's colour; cut-out */
    KLY_PROC_SLOT_CANOPY,     /* the solid canopy under them (LEAVES, opaque), the plant's colour darkened */
    KLY_PROC_SLOT_NEEDLE_CARD,/* pine sprays (NEEDLES), the plant's colour; cut-out */
    KLY_PROC_SLOT_NEEDLE_FILL,/* the solid tiers under them (NEEDLES, opaque), darkened */
    KLY_PROC_SLOT_BARK,       /* trunks and branches (BARK), the stem colour */
    KLY_PROC_SLOT_STONE,      /* rock (STONE, projected in object space), the plant's colour, moss of the stem colour on top */
    KLY_PROC_SLOT_PALE_BARK,  /* birch trunks and branches (BIRCH_BARK), the stem colour */
    KLY_PROC_SLOT_COUNT,
} KlyProcSlot;

enum {
    KLY_PROC_VERTEX_CARD = 1u << 0,      /* a cut-out card (alpha tested) */
    KLY_PROC_VERTEX_TRIPLANAR = 1u << 1, /* textured by object-space projection, not its UV */
};

typedef struct KlyProcVertex {
    KlyVec3 pos, normal;      /* normals are smooth, bent outwards over clumps and canopies */
    KlyVec2 uv;               /* may run past 1 where a texture tiles (bark) */
    uint8_t slot;             /* KlyProcSlot */
    uint8_t bend;             /* wind weight: 0 = rigid (roots, trunk base) .. 255 = free (tips) */
    uint8_t ao;               /* baked occlusion: 255 = open */
    uint8_t flags;            /* KLY_PROC_VERTEX_* */
} KlyProcVertex;

typedef struct KlyProcMesh {
    KlyVec(KlyProcVertex) verts;
    KlyVec(uint32_t) indices; /* triangle list, counter-clockwise fronts; cards carry a triangle per side */
} KlyProcMesh;
void kly_procgen_mesh_free(KlyProcMesh *m);
uint64_t kly_procgen_mesh_hash(const KlyProcMesh *m);

typedef enum KlyProcPlant {
    KLY_PROC_GRASS,           /* a clump of 5-9 curved blades */
    KLY_PROC_FLOWER,          /* a few stems and leaves with flower heads */
    KLY_PROC_BUSH,            /* a dome of canopy blobs and leaf sprays */
    KLY_PROC_TREE,            /* an oak-like broadleaf: curved trunk, limbs, a round crown of leafy clumps */
    KLY_PROC_PINE,            /* a conifer of open, irregular whorls of branches ending in needle pads */
    KLY_PROC_ROCK,            /* a noise-displaced rounded boulder */
    KLY_PROC_BIRCH,           /* a tall slender broadleaf: pale trunk, airy narrow crown of small clumps */
    KLY_PROC_ROUND_TREE,      /* a small bushy tree: short trunk, wide rounded crown */
    KLY_PROC_SPRUCE,          /* a dense conical conifer: overlapping skirts of needle sprays */
    KLY_PROC_DEAD_TREE,       /* a bare tree: trunk, forked limbs and twigs */
    KLY_PROC_REED,            /* a reed clump: tall narrow leaves round stalks with brown seed heads */
    KLY_PROC_PLANT_COUNT,
} KlyProcPlant;

#define KLY_PROCGEN_LODS 3u

/* Levels of detail a plant has (1..KLY_PROCGEN_LODS; grass, flowers and reeds 2). */
uint32_t kly_procgen_plant_lods(KlyProcPlant kind);
/* A plant at a level of detail (0 = full, higher = fewer triangles; the
 * last level of trees, bushes and rocks is closed solid shapes without
 * cards, what HLODs bake). `seed` picks the variant: the same seed gives
 * the same plant at every level. Unit height (rocks: about 1 across, sunk
 * a little), standing on the origin, +Y up. Trees vary by seed in their
 * proportions, crown asymmetry, lean, trunk curve, limbs and tiers. */
void kly_procgen_plant(KlyProcPlant kind, uint32_t seed, uint32_t lod, KlyProcMesh *out);
/* The same at an age in (0, 1]: 1 = mature (kly_procgen_plant); younger
 * trees are slimmer, with a smaller, sparser crown (fewer tiers on a
 * conifer). Other plants ignore it. */
void kly_procgen_plant_aged(KlyProcPlant kind, uint32_t seed, float age, uint32_t lod, KlyProcMesh *out);
/* Trees: the kinds that take an age (broadleaves, conifers, the dead tree). */
static inline bool kly_procgen_plant_is_tree(KlyProcPlant kind) {
    return kind == KLY_PROC_TREE || kind == KLY_PROC_PINE || (kind >= KLY_PROC_BIRCH && kind <= KLY_PROC_DEAD_TREE);
}
const char *kly_procgen_plant_name(KlyProcPlant kind);

KLY_EXTERN_C_END

#endif
