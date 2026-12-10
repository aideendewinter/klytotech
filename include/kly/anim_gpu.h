/* Klytotech — GPU skinning and morph targets.
 *
 * Each animated mesh instance (KlySkinInstance) owns GPU copies of its rest
 * vertices, skin weights, centres of rotation (when the mesh has them) and
 * vertex-major morph entries (anim_mesh.h), a
 * per-instance output vertex buffer in the renderer's KlyGpuVertex layout,
 * and a buffer of the previous frame's output positions (motion vectors).
 * The output feeds the normal mesh path unchanged: the instance is a
 * KlyRenderZone (render.h) cooked from the mesh as one instanced draw per
 * submesh, whose vertex buffer the skinning pass rewrites every frame. Add
 * it to a view like any zone (KlyViewZone with the offset of the zone the
 * entity lives in). Animated meshes are never merged into static batches
 * or HLODs (they are not KlyStaticMesh instances of a zone).
 *
 * Per frame (main thread, inside kly_rhi_frame_begin/end, before the views
 * that draw the instances are executed):
 *
 *   kly_skin_instance_update(inst, palette, weights)   CPU: palette + weights
 *   kly_skin_gpu_execute(gpu)                          GPU: one submission
 *
 * kly_skin_gpu_execute records, for every instance updated since the last
 * call: uploads (palette, morph weights, cluster bounds), a copy of the
 * current output positions into the previous-positions buffer, then one
 * compute dispatch (morphs, then linear-blend, dual-quaternion or
 * centre-of-rotation skinning; the palette goes up per mode: 64-byte
 * matrices, 48-byte dual quaternions plus scale, or for centres of
 * rotation 64 bytes per joint, the affine 3x4's rows then the joint's
 * rotation quaternion; see shaders/skin.slang)
 * writing the output; barriers leave the vertex buffer readable by the
 * graphics stages and the cluster buffer by culling, so views submitted
 * after it on the graphics queue see this frame's vertices.
 *
 * Output space is the palette's: pass palette = object * model(bone) *
 * inverse_bind (kly_anim_palette with the entity's zone-local transform),
 * so vertices land in zone space and the zone draws with an identity
 * instance. Cluster and zone bounds are replaced each update by the
 * conservative deformed bounds (kly_anim_deformed_bounds), so GPU culling
 * stays correct while the mesh moves. kly_anim_deform is the CPU reference
 * the GPU path is tested against. */
#ifndef KLY_ANIM_GPU_H
#define KLY_ANIM_GPU_H

#include "anim_mesh.h"
#include "render.h"

KLY_EXTERN_C_BEGIN

typedef struct KlySkinGpu KlySkinGpu;
typedef struct KlySkinInstance KlySkinInstance;

/* NULL if the compute pipeline can't be created. */
KlySkinGpu *kly_skin_gpu_create(KlyRenderer *r);
void kly_skin_gpu_destroy(KlySkinGpu *g);

/* Uploads the mesh (blocking) and creates its render zone. materials:
 * one per material index the mesh's submeshes use. */
KlySkinInstance *kly_skin_instance_create(KlySkinGpu *g, const KlyAnimMesh *mesh, const KlyMaterialDesc *materials,
                                          uint32_t material_count, KlySkinningMode mode);
void kly_skin_instance_destroy(KlySkinGpu *g, KlySkinInstance *inst);
/* palette: joint_count matrices (a rigid mesh: 1); weights: morph_count
 * (or NULL = default weights). Copied; takes effect at the next execute.
 * A mesh re-baked in place (kly_anim_mesh_assign) keeps its instance: the
 * next execute uploads only the parts that changed (rest vertices, skin
 * weights, morph targets) and keeps the instance's render zone (index
 * buffer and clusters, cooked from the mesh it was created with: the same
 * triangles, so only the draw order of their clusters may differ from a
 * fresh instance's). */
void kly_skin_instance_update(KlySkinInstance *inst, const KlyMat4 *palette, const float *weights);
void kly_skin_instance_set_mode(KlySkinInstance *inst, KlySkinningMode mode);
KlyRenderZone *kly_skin_instance_zone(const KlySkinInstance *inst);
/* Output vertices (KlyGpuVertex, vertex_count) and previous positions
 * (float4 per vertex, xyz in the output space of the previous execute;
 * equal to the current ones after the first). They are the zone's own
 * buffers (kly_renderer_zone_vertices / kly_renderer_zone_prev_positions),
 * so the renderer's velocity pass draws the deformation's motion. */
KlyBuffer kly_skin_instance_vertices(const KlySkinInstance *inst);
KlyBuffer kly_skin_instance_prev_positions(const KlySkinInstance *inst);
uint32_t kly_skin_instance_vertex_count(const KlySkinInstance *inst);
KlyAabb kly_skin_instance_bounds(const KlySkinInstance *inst);

/* Records and submits the skinning of every instance updated since the
 * last call (graphics queue). Returns the number of instances skinned. */
uint32_t kly_skin_gpu_execute(KlySkinGpu *g);
/* Bytes of re-baked mesh contents uploaded so far (statistics, tests). */
uint64_t kly_skin_gpu_rebake_bytes(const KlySkinGpu *g);

KLY_EXTERN_C_END

#endif
