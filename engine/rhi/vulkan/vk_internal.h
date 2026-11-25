/* Vulkan backend internals, shared by the files in engine/rhi/vulkan only. */
#ifndef KLY_VK_INTERNAL_H
#define KLY_VK_INTERNAL_H

#include "rhi/rhi_internal.h"

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <volk.h>
#include <vk_mem_alloc.h>

/* Bindless heap bindings (shaders/bindless.slang must match). */
enum {
    VK_BIND_TEXTURES = 0,
    VK_BIND_SAMPLERS = 1,
    VK_BIND_BUFFERS = 2,
    VK_BIND_STORAGE_IMAGES = 3,
    VK_BIND_COUNT = 4,
};

#define VK_MAX_MIPS 16u
#define VK_QUERIES_PER_FRAME 1024u
#define VK_MAX_PHYS_QUEUES 3u

typedef struct VkBufferRes {
    VkBuffer buffer;
    VmaAllocation alloc;
    void *mapped;
    uint64_t size;
    uint32_t usage;
    KlyMemory memory;
    uint32_t bindless;
} VkBufferRes;

typedef struct VkTextureRes {
    VkImage image;
    VmaAllocation alloc; /* NULL: swapchain image, or aliased into a transient heap */
    VkDeviceMemory external; /* exportable / imported memory (owned), else NULL */
    bool owns_image;
    VkImageView view;
    VkImageView mip_views[VK_MAX_MIPS]; /* storage views, one per mip */
    VkFormat format;
    VkImageAspectFlags aspect;
    KlyTextureDesc desc;
    uint32_t bindless;
    uint32_t storage_bindless[VK_MAX_MIPS];
    bool written; /* a blocking upload reached it (later ones address single subresources) */
} VkTextureRes;

typedef struct VkSamplerRes {
    VkSampler sampler;
    uint32_t bindless;
} VkSamplerRes;

typedef struct VkPipelineRes {
    VkPipeline pipeline;
    VkPipelineBindPoint bind_point;
} VkPipelineRes;

typedef enum VkDeferredKind {
    VK_DEFER_BUFFER,
    VK_DEFER_TEXTURE,
    VK_DEFER_SAMPLER,
    VK_DEFER_PIPELINE,
    VK_DEFER_MEMORY,
} VkDeferredKind;

typedef struct VkDeferred {
    VkDeferredKind kind;
    uint64_t frame; /* released once this frame has completed */
    union {
        VkBufferRes buffer;
        VkTextureRes texture;
        VkSamplerRes sampler;
        VkPipelineRes pipeline;
        VmaAllocation memory;
    } u;
} VkDeferred;

/* A physical queue. Logical KlyQueues map onto these (several may share one). */
typedef struct VkPhysQueue {
    VkQueue queue;
    uint32_t family;
    VkSemaphore timeline;
    uint64_t next_value;  /* last value signalled by a submit */
    bool timestamps;
    KlyMutex lock;
} VkPhysQueue;

typedef enum VkCmdState { VK_CMD_FREE, VK_CMD_RECORDING, VK_CMD_SUBMITTED } VkCmdState;

#define VK_PROFILE_STACK 16u

struct KlyCmd {
    KlyRhi *rhi;
    KlyQueue queue;
    uint32_t phys;
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkCmdState state;
    uint64_t submitted_value; /* timeline value on phys queue */
    VkPipelineBindPoint bound_point;
    bool rendering;
    uint32_t profile_stack[VK_PROFILE_STACK];
    uint32_t profile_depth;
    uint64_t frame;
};

typedef KlyVec(KlyCmd *) VkCmdList;

typedef struct VkScopeRecord {
    const char *name;
    uint32_t depth;
    uint32_t queue;
    uint32_t begin_query, end_query;
} VkScopeRecord;

typedef KlyVec(VkScopeRecord) VkScopeVec;

typedef struct VkFrame {
    uint64_t frame_index;
    uint64_t values[VK_MAX_PHYS_QUEUES]; /* timeline values the frame's work ends at */
    /* staging ring segment */
    uint64_t staging_head;
    /* timestamps */
    VkQueryPool queries;
    _Atomic uint32_t query_next;
    VkScopeVec scopes;
    KlyMutex scope_lock;
    bool scopes_pending;
} VkFrame;

typedef struct VkPipelineCacheHeader {
    uint32_t magic, version;
    uint32_t vendor_id, device_id, driver_version;
    uint8_t uuid[VK_UUID_SIZE];
    uint64_t data_size;
} VkPipelineCacheHeader;

struct KlyRhi {
    KlyRhiDesc desc;
    KlyRhiInfo info;
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger;
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    VkDevice device;
    VmaAllocator vma;
    bool debug_utils;
    bool bc_enabled; /* textureCompressionBC */
    bool external_memory; /* VK_KHR_external_memory_fd / _win32 enabled */
    _Atomic uint32_t validation_errors;

    VkPhysQueue queues[VK_MAX_PHYS_QUEUES];
    uint32_t queue_count;
    uint32_t queue_map[KLY_QUEUE_COUNT]; /* KlyQueue -> physical queue */
    uint32_t families[VK_MAX_PHYS_QUEUES];
    uint32_t family_count; /* distinct families, for concurrent sharing */

    /* bindless heap */
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool desc_pool;
    VkDescriptorSet heap;
    VkPipelineLayout layout;
    RhiSlotAlloc slots[VK_BIND_COUNT];
    KlyMutex heap_lock;

    VkPipelineCache pipeline_cache;

    /* resources (pool alloc/release under res_lock) */
    KlyMutex res_lock;
    RhiPool buffers, textures, samplers, pipelines;
    KlyVec(VkDeferred) deferred;

    /* command lists, per physical queue */
    KlyMutex cmd_lock;
    VkCmdList cmds[VK_MAX_PHYS_QUEUES];

    /* frames */
    uint64_t frame_index;
    uint64_t completed_frame; /* every frame < this has finished on the GPU */
    VkFrame frames[KLY_MAX_FRAMES_IN_FLIGHT];

    /* staging ring: one segment per frame slot */
    KlyBuffer staging;
    uint8_t *staging_ptr;
    uint64_t staging_segment;
    _Atomic uint64_t staging_used; /* bytes used in the current slot's segment */

    /* last completed frame's GPU scopes */
    KlyVec(KlyGpuScope) scope_results;
};

/* vk_device.c */
void vk_check_result(VkResult r, const char *what, const char *file, int line);
#define VK_CHECK(expr) vk_check_result((expr), #expr, __FILE__, __LINE__)
void vk_set_name(KlyRhi *rhi, VkObjectType type, uint64_t handle, const char *name);
uint32_t vk_phys_queue(const KlyRhi *rhi, KlyQueue q);
/* Completed value of a physical queue's timeline. */
uint64_t vk_queue_completed(KlyRhi *rhi, uint32_t phys);
void vk_queue_wait(KlyRhi *rhi, uint32_t phys, uint64_t value);
/* Frame index whose work every resource destroyed now could be used by. */
uint64_t vk_current_frame(const KlyRhi *rhi);

/* vk_resources.c */
VkFormat vk_format(KlyFormat f);
KlyFormat vk_format_from_vk(VkFormat f);
void vk_defer(KlyRhi *rhi, const VkDeferred *d);
void vk_release_deferred(KlyRhi *rhi, uint64_t completed_frame);
void vk_destroy_all_resources(KlyRhi *rhi);
VkBufferRes *vk_buffer(KlyRhi *rhi, KlyBuffer b);
VkTextureRes *vk_texture(KlyRhi *rhi, KlyTexture t);
VkPipelineRes *vk_pipeline(KlyRhi *rhi, KlyPipeline p);
/* Wraps an image the RHI does not own (swapchain). */
KlyTexture vk_texture_wrap(KlyRhi *rhi, VkImage image, const KlyTextureDesc *desc);
/* A texture or buffer placed at `offset` inside `memory` (transient heaps). */
KlyTexture vk_texture_create_aliased(KlyRhi *rhi, const KlyTextureDesc *desc, VmaAllocation memory,
                                     uint64_t offset);
KlyBuffer vk_buffer_create_aliased(KlyRhi *rhi, const KlyBufferDesc *desc, VmaAllocation memory,
                                   uint64_t offset);
bool vk_texture_requirements(KlyRhi *rhi, const KlyTextureDesc *desc, VkMemoryRequirements *out);
bool vk_buffer_requirements(KlyRhi *rhi, const KlyBufferDesc *desc, VkMemoryRequirements *out);
VmaAllocation vk_memory_alloc(KlyRhi *rhi, const VkMemoryRequirements *req);
void vk_memory_free_deferred(KlyRhi *rhi, VmaAllocation alloc);

/* vk_cmd.c */
void vk_access_to_vk(uint32_t access, VkPipelineStageFlags2 *stages, VkAccessFlags2 *flags);
VkImageLayout vk_layout(KlyLayout l);
void vk_cmd_lists_destroy(KlyRhi *rhi);
/* Barriers with explicit image layouts (NULL = derived from the accesses). */
void vk_cmd_barriers_layouts(KlyCmd *cmd, const KlyBarrier *barriers, const KlyLayout *old_layouts,
                             const KlyLayout *new_layouts, uint32_t count);
void vk_frame_resolve_scopes(KlyRhi *rhi, VkFrame *f);

/* vk_pipeline.c */
bool vk_pipeline_cache_init(KlyRhi *rhi);
void vk_pipeline_cache_destroy(KlyRhi *rhi);

/* vk_swapchain.c */
const char *vk_surface_extension(KlyWindowSystem ws);

#endif
