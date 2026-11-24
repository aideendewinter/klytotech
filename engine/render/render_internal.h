/* Render module internals, shared by the files in engine/render only. */
#ifndef KLY_RENDER_INTERNAL_H
#define KLY_RENDER_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"

_Static_assert(sizeof(KlyGpuVertex) == 32, "KlyGpuVertex layout is shared with shaders");
_Static_assert(sizeof(KlyGpuCluster) == 64, "KlyGpuCluster layout is shared with shaders");
_Static_assert(sizeof(KlyGpuInstance) == 96, "KlyGpuInstance layout is shared with shaders");
_Static_assert(sizeof(KlyDrawItem) == 8, "KlyDrawItem layout is shared with shaders");
_Static_assert(sizeof(KlyDrawGroup) == 24, "KlyDrawGroup layout is shared with shaders");

/* Octahedral encoding of a unit vector as snorm16x2. */
uint32_t render_oct_encode(KlyVec3 n);
KlyVec3 render_oct_decode(uint32_t packed);

/* Upper 3x3 inverse transpose (normal matrix) of an affine transform. */
void render_normal_matrix(KlyMat4 m, float out[3][3]);
float render_max_scale(KlyMat4 m);

/* GPU material record (shaders/render_common.slang). */
typedef struct RenderGpuMaterial {
    float base_color[4];
    float roughness, metallic;
    uint32_t base_color_texture;
    uint32_t flags;
} RenderGpuMaterial;
_Static_assert(sizeof(RenderGpuMaterial) == 32, "material layout is shared with shaders");

#endif
