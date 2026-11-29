/* Klytotech — rendering hardware interface (RHI).
 *
 * A thin, explicit graphics API modelled on Vulkan 1.3 (dynamic rendering,
 * synchronization2, descriptor indexing). Nothing backend-specific appears
 * here, so D3D12 or Metal backends can be added later; the only backend today
 * is Vulkan (engine/rhi/vulkan/).
 *
 * Key rules:
 * - Resources are 32-bit generational handles. A stale handle is detected
 *   (logged, ignored), never dereferenced. Destruction is deferred until the
 *   GPU has finished every frame that could have used the resource.
 * - Bindless: one global descriptor heap holds sampled textures, samplers,
 *   storage buffers and storage images. Shaders index it with the IDs from
 *   kly_rhi_*_bindless(), passed in push constants or per-draw data. There are
 *   no per-draw descriptor sets; every pipeline shares one layout (the heap
 *   plus KLY_PUSH_CONSTANT_SIZE bytes of push constants).
 *   Slang declarations matching the heap are in shaders/bindless.slang.
 * - Command lists are recorded on any thread (kly_rhi_cmd_begin is
 *   thread-safe; one list is used by one thread at a time) and submitted on
 *   the render thread, inside the frame they were begun in.
 * - Frames: kly_rhi_frame_begin waits until the frame slot's previous GPU work
 *   is done, then releases deferred destructions and reclaims staging memory.
 * - Synchronization is explicit (kly_cmd_barriers) or computed by the render
 *   graph (render_graph.h). Accesses are described with KlyRhiAccess flags.
 * - Resources are shared between queue families (concurrent sharing), so
 *   crossing queues needs a semaphore wait (KlySyncPoint) but no ownership
 *   transfer.
 * - The render graph tracks texture state per texture; explicit barriers
 *   (KlyBarrier) can address a range of mips and layers, so one mip or
 *   layer can be uploaded while the others keep their contents. */
#ifndef KLY_RHI_H
#define KLY_RHI_H

#include "base.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyRhi KlyRhi;
typedef struct KlyCmd KlyCmd;
typedef struct KlySwapchain KlySwapchain;

/* ---- Handles ------------------------------------------------------------
 * Low KLY_HANDLE_INDEX_BITS bits: slot index; high bits: generation (never 0,
 * so id 0 is always the null handle). */

typedef struct KlyBuffer { uint32_t id; } KlyBuffer;
typedef struct KlyTexture { uint32_t id; } KlyTexture;
typedef struct KlySampler { uint32_t id; } KlySampler;
typedef struct KlyPipeline { uint32_t id; } KlyPipeline;

#define KLY_HANDLE_INDEX_BITS 20u
#define KLY_HANDLE_INDEX_MASK ((1u << KLY_HANDLE_INDEX_BITS) - 1u)
#define KLY_HANDLE_MAX_GENERATION ((1u << (32u - KLY_HANDLE_INDEX_BITS)) - 1u)
static inline uint32_t kly_handle_index(uint32_t id) { return id & KLY_HANDLE_INDEX_MASK; }
static inline uint32_t kly_handle_generation(uint32_t id) { return id >> KLY_HANDLE_INDEX_BITS; }

/* Bindless index meaning "no resource". */
#define KLY_BINDLESS_NONE 0xffffffffu
/* Bytes of push constants every pipeline can use (Vulkan's guaranteed minimum). */
#define KLY_PUSH_CONSTANT_SIZE 128u
#define KLY_MAX_COLOR_TARGETS 8u
#define KLY_MAX_FRAMES_IN_FLIGHT 3u

/* ---- Formats ------------------------------------------------------------- */

typedef enum KlyFormat {
    KLY_FORMAT_UNDEFINED,
    KLY_FORMAT_R8_UNORM,
    KLY_FORMAT_RG8_UNORM,
    KLY_FORMAT_RGBA8_UNORM,
    KLY_FORMAT_RGBA8_SRGB,
    KLY_FORMAT_BGRA8_UNORM,
    KLY_FORMAT_BGRA8_SRGB,
    KLY_FORMAT_RGB10A2_UNORM,
    KLY_FORMAT_R11G11B10_FLOAT,
    KLY_FORMAT_R16_FLOAT,
    KLY_FORMAT_RG16_FLOAT,
    KLY_FORMAT_RGBA16_FLOAT,
    KLY_FORMAT_R32_FLOAT,
    KLY_FORMAT_RG32_FLOAT,
    KLY_FORMAT_RGB32_FLOAT, /* vertex input only */
    KLY_FORMAT_RGBA32_FLOAT,
    KLY_FORMAT_R32_UINT,
    KLY_FORMAT_RG32_UINT,
    KLY_FORMAT_RGBA32_UINT,
    KLY_FORMAT_D32_FLOAT,
    KLY_FORMAT_D24_UNORM_S8_UINT,
    KLY_FORMAT_D32_FLOAT_S8_UINT,
    KLY_FORMAT_BC1_RGBA_UNORM,
    KLY_FORMAT_BC1_RGBA_SRGB,
    KLY_FORMAT_BC3_UNORM,
    KLY_FORMAT_BC3_SRGB,
    KLY_FORMAT_BC5_UNORM,
    KLY_FORMAT_BC7_UNORM,
    KLY_FORMAT_BC7_SRGB,
    KLY_FORMAT_BC4_UNORM,
    KLY_FORMAT_BC6H_UFLOAT,
    KLY_FORMAT_COUNT,
} KlyFormat;

typedef struct KlyFormatInfo {
    uint8_t block_bytes; /* bytes per texel, or per block for compressed formats */
    uint8_t block_w, block_h;
    bool depth, stencil, srgb, compressed;
} KlyFormatInfo;

KlyFormatInfo kly_format_info(KlyFormat format);
/* Tightly packed size of one mip level of one layer/slice. */
uint64_t kly_format_mip_bytes(KlyFormat format, uint32_t width, uint32_t height, uint32_t mip);

/* ---- Access and synchronization -------------------------------------------
 * How a command uses a resource. Barriers go from one access set to
 * another; the backend derives stages, access masks and image layouts. */

typedef enum KlyRhiAccess {
    KLY_RHI_ACCESS_NONE = 0,
    KLY_RHI_ACCESS_INDIRECT = 1u << 0,
    KLY_RHI_ACCESS_INDEX = 1u << 1,
    KLY_RHI_ACCESS_VERTEX = 1u << 2,
    KLY_RHI_ACCESS_UNIFORM = 1u << 3,
    KLY_RHI_ACCESS_SHADER_READ = 1u << 4,   /* graphics stages: sampled or storage read */
    KLY_RHI_ACCESS_SHADER_WRITE = 1u << 5,  /* graphics stages: storage write */
    KLY_RHI_ACCESS_COMPUTE_READ = 1u << 6,
    KLY_RHI_ACCESS_COMPUTE_WRITE = 1u << 7,
    KLY_RHI_ACCESS_COLOR_TARGET = 1u << 8,  /* colour attachment read/write */
    KLY_RHI_ACCESS_DEPTH_WRITE = 1u << 9,   /* depth attachment test + write */
    KLY_RHI_ACCESS_DEPTH_READ = 1u << 10,   /* depth attachment test, read-only */
    KLY_RHI_ACCESS_TRANSFER_READ = 1u << 11,
    KLY_RHI_ACCESS_TRANSFER_WRITE = 1u << 12,
    KLY_RHI_ACCESS_HOST_READ = 1u << 13,
    KLY_RHI_ACCESS_HOST_WRITE = 1u << 14,
    KLY_RHI_ACCESS_PRESENT = 1u << 15,
} KlyRhiAccess;

#define KLY_RHI_ACCESS_WRITE_MASK                                                                  \
    (KLY_RHI_ACCESS_SHADER_WRITE | KLY_RHI_ACCESS_COMPUTE_WRITE | KLY_RHI_ACCESS_COLOR_TARGET |           \
     KLY_RHI_ACCESS_DEPTH_WRITE | KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_HOST_WRITE)
#define KLY_RHI_ACCESS_READ_MASK                                                                   \
    (KLY_RHI_ACCESS_INDIRECT | KLY_RHI_ACCESS_INDEX | KLY_RHI_ACCESS_VERTEX | KLY_RHI_ACCESS_UNIFORM |         \
     KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_DEPTH_READ |                \
     KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_HOST_READ | KLY_RHI_ACCESS_PRESENT)
/* Accesses a compute or transfer queue can perform. */
#define KLY_RHI_ACCESS_COMPUTE_QUEUE_MASK                                                          \
    (KLY_RHI_ACCESS_INDIRECT | KLY_RHI_ACCESS_UNIFORM | KLY_RHI_ACCESS_COMPUTE_READ |                      \
     KLY_RHI_ACCESS_COMPUTE_WRITE | KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_TRANSFER_WRITE)

static inline bool kly_rhi_access_writes(uint32_t a) { return (a & KLY_RHI_ACCESS_WRITE_MASK) != 0; }

/* Image layout implied by an access set. Any write other than attachment or
 * transfer means storage, which uses GENERAL. */
typedef enum KlyLayout {
    KLY_LAYOUT_UNDEFINED,
    KLY_LAYOUT_GENERAL,
    KLY_LAYOUT_COLOR_TARGET,
    KLY_LAYOUT_DEPTH_TARGET,
    KLY_LAYOUT_DEPTH_READ_ONLY,
    KLY_LAYOUT_SHADER_READ_ONLY,
    KLY_LAYOUT_TRANSFER_SRC,
    KLY_LAYOUT_TRANSFER_DST,
    KLY_LAYOUT_PRESENT,
} KlyLayout;

KlyLayout kly_access_layout(uint32_t access);

typedef enum KlyQueue {
    KLY_QUEUE_GRAPHICS,
    KLY_QUEUE_COMPUTE,  /* async compute; falls back to graphics if absent */
    KLY_QUEUE_TRANSFER, /* streaming uploads; falls back to graphics if absent */
    KLY_QUEUE_COUNT,
} KlyQueue;

/* A point on a queue's timeline: "everything submitted up to here". */
typedef struct KlySyncPoint {
    uint32_t queue; /* KlyQueue */
    uint64_t value; /* 0 = nothing to wait for */
} KlySyncPoint;

/* ---- Device ---------------------------------------------------------------- */

typedef enum KlyRhiValidation {
    KLY_RHI_VALIDATION_AUTO, /* on in debug builds when the layer is installed */
    KLY_RHI_VALIDATION_OFF,
    KLY_RHI_VALIDATION_ON,   /* on when installed (warns when not) */
} KlyRhiValidation;

typedef enum KlyWindowSystem {
    KLY_WINDOW_NONE, /* headless */
    KLY_WINDOW_WIN32,
    KLY_WINDOW_XLIB,
    KLY_WINDOW_XCB,
    KLY_WINDOW_WAYLAND,
    KLY_WINDOW_METAL,
} KlyWindowSystem;

typedef struct KlyRhiDesc {
    const char *app_name;
    KlyRhiValidation validation;
    uint32_t frames_in_flight;   /* default 2, at most KLY_MAX_FRAMES_IN_FLIGHT */
    KlyWindowSystem window_system; /* enables surface support for this system */
    const char *pipeline_cache_path; /* on-disk pipeline cache; NULL = none */
    const char *device_name_hint;    /* prefer a device whose name contains this */
    uint64_t staging_ring_size;      /* bytes per frame of upload staging, default 16 MiB */
    bool disable_async_compute;
    bool disable_transfer_queue;
} KlyRhiDesc;

typedef struct KlyRhiInfo {
    char device_name[256];
    uint32_t vendor_id, device_id;
    bool software;       /* CPU implementation such as lavapipe */
    bool validation;     /* validation layer active */
    bool async_compute;  /* KLY_QUEUE_COMPUTE is a separate queue */
    bool transfer_queue; /* KLY_QUEUE_TRANSFER is a separate queue */
    bool timestamps;
    double timestamp_period_ns;
    uint32_t frames_in_flight;
    uint32_t max_bindless_textures, max_bindless_samplers;
    uint32_t max_bindless_buffers, max_bindless_storage_images;
    /* Textures can be shared with other processes (see "External memory"). */
    bool external_memory;
    uint8_t device_uuid[16]; /* VkPhysicalDeviceIDProperties::deviceUUID */
    uint8_t driver_uuid[16];
} KlyRhiInfo;

/* Returns NULL (and logs why) when no suitable device exists. */
KlyRhi *kly_rhi_create(const KlyRhiDesc *desc);
/* Waits for the GPU, releases everything and saves the pipeline cache. */
void kly_rhi_destroy(KlyRhi *rhi);
const KlyRhiInfo *kly_rhi_info(const KlyRhi *rhi);
/* Validation-layer errors reported since creation (tests expect 0). */
uint32_t kly_rhi_validation_errors(const KlyRhi *rhi);
/* Live resources by kind, for leak checks: buffers, textures, samplers, pipelines. */
void kly_rhi_live_counts(const KlyRhi *rhi, uint32_t out_counts[4]);
/* Destructions waiting for the GPU to finish a frame. */
uint32_t kly_rhi_pending_destructions(const KlyRhi *rhi);

/* ---- Frames and submission --------------------------------------------- */

void kly_rhi_frame_begin(KlyRhi *rhi);
void kly_rhi_frame_end(KlyRhi *rhi);
uint64_t kly_rhi_frame_index(const KlyRhi *rhi);
/* Frame slot in [0, frames_in_flight): per-frame resources are indexed by it. */
uint32_t kly_rhi_frame_slot(const KlyRhi *rhi);

/* Thread-safe. The list must be submitted in the current frame. */
KlyCmd *kly_rhi_cmd_begin(KlyRhi *rhi, KlyQueue queue);
KlyQueue kly_cmd_queue(const KlyCmd *cmd);

typedef struct KlySubmitDesc {
    KlyCmd *const *cmds;
    uint32_t cmd_count;
    const KlySyncPoint *waits; /* other queues' sync points to wait for */
    uint32_t wait_count;
    /* Wait for this swapchain's acquired image and signal its present. */
    KlySwapchain *swapchain;
} KlySubmitDesc;

/* Render thread only. All lists must share a queue. They are consumed. */
KlySyncPoint kly_rhi_submit(KlyRhi *rhi, const KlySubmitDesc *desc);
bool kly_rhi_sync_done(KlyRhi *rhi, KlySyncPoint point);
void kly_rhi_sync_wait(KlyRhi *rhi, KlySyncPoint point);
/* Waits for all queues and releases every deferred destruction. */
void kly_rhi_wait_idle(KlyRhi *rhi);

/* ---- Buffers --------------------------------------------------------------- */

typedef enum KlyBufferUsage {
    KLY_BUFFER_VERTEX = 1u << 0,
    KLY_BUFFER_INDEX = 1u << 1,
    KLY_BUFFER_UNIFORM = 1u << 2,
    KLY_BUFFER_STORAGE = 1u << 3, /* gets a bindless storage-buffer slot */
    KLY_BUFFER_INDIRECT = 1u << 4,
    KLY_BUFFER_TRANSFER_SRC = 1u << 5,
    KLY_BUFFER_TRANSFER_DST = 1u << 6,
} KlyBufferUsage;

typedef enum KlyMemory {
    KLY_MEMORY_GPU,      /* device local */
    KLY_MEMORY_UPLOAD,   /* host visible + coherent, persistently mapped, CPU writes */
    KLY_MEMORY_READBACK, /* host cached + coherent, persistently mapped, CPU reads */
} KlyMemory;

typedef struct KlyBufferDesc {
    uint64_t size;
    uint32_t usage; /* KlyBufferUsage; transfer usage is always added */
    KlyMemory memory;
    const char *name;
} KlyBufferDesc;

KlyBuffer kly_rhi_buffer_create(KlyRhi *rhi, const KlyBufferDesc *desc);
void kly_rhi_buffer_destroy(KlyRhi *rhi, KlyBuffer buffer);
/* Persistent mapping for UPLOAD/READBACK buffers; NULL for GPU memory. */
void *kly_rhi_buffer_map(KlyRhi *rhi, KlyBuffer buffer);
uint64_t kly_rhi_buffer_size(KlyRhi *rhi, KlyBuffer buffer);
/* Storage-buffer heap index, or KLY_BINDLESS_NONE without STORAGE usage. */
uint32_t kly_rhi_buffer_bindless(KlyRhi *rhi, KlyBuffer buffer);

/* ---- Textures and samplers ---------------------------------------------- */

typedef enum KlyTextureUsage {
    KLY_TEXTURE_SAMPLED = 1u << 0,      /* bindless sampled-texture slot */
    KLY_TEXTURE_STORAGE = 1u << 1,      /* bindless storage-image slot per mip */
    KLY_TEXTURE_COLOR_TARGET = 1u << 2,
    KLY_TEXTURE_DEPTH_TARGET = 1u << 3,
    KLY_TEXTURE_TRANSFER_SRC = 1u << 4,
    KLY_TEXTURE_TRANSFER_DST = 1u << 5,
} KlyTextureUsage;

typedef enum KlyTextureType {
    KLY_TEXTURE_2D,
    KLY_TEXTURE_2D_ARRAY,
    KLY_TEXTURE_CUBE,
    KLY_TEXTURE_3D,
} KlyTextureType;

typedef struct KlyTextureDesc {
    KlyTextureType type;
    KlyFormat format;
    uint32_t width, height;
    uint32_t depth_or_layers; /* 0 = 1; cube maps: 6 */
    uint32_t mip_levels;      /* 0 = 1 */
    uint32_t usage;           /* KlyTextureUsage */
    const char *name;
} KlyTextureDesc;

KlyTexture kly_rhi_texture_create(KlyRhi *rhi, const KlyTextureDesc *desc);

/* ---- External memory --------------------------------------------------------
 * A texture whose memory another process on the same GPU can import (play
 * mode's frames): VK_KHR_external_memory_fd (an opaque file descriptor) on
 * Linux, VK_KHR_external_memory_win32 (an opaque NT handle) on Windows.
 * Available when KlyRhiInfo.external_memory is set; both sides must report
 * the same device and driver UUIDs and use the same texture description.
 *
 *  - The exporter gets a handle it owns (close it, or pass it on: a file
 *    descriptor over a Unix socket or with pidfd_getfd, a handle with
 *    DuplicateHandle) plus the allocation size and memory type.
 *  - Importing takes ownership of the handle on success (POSIX; on Windows
 *    the caller keeps its handle).
 *  - The RHI adds no cross-process synchronisation: the writer waits for its
 *    GPU work before telling the reader a new image is there. The image is
 *    handed over in KLY_LAYOUT_GENERAL with queue family ownership released
 *    to / acquired from outside the device (kly_cmd_external_release /
 *    kly_cmd_external_acquire). Exported and imported textures use the
 *    graphics queue only. */
typedef struct KlyExternalMemory {
    int64_t handle;       /* file descriptor or HANDLE; -1 = none */
    uint64_t size;        /* allocation size in bytes */
    uint32_t memory_type; /* memory type index (identical devices agree on it) */
} KlyExternalMemory;

KlyTexture kly_rhi_texture_create_exportable(KlyRhi *rhi, const KlyTextureDesc *desc, KlyExternalMemory *out);
KlyTexture kly_rhi_texture_import(KlyRhi *rhi, const KlyTextureDesc *desc, const KlyExternalMemory *mem);
/* Closes a handle that was not imported. */
void kly_rhi_external_close(KlyExternalMemory *mem);
/* Whether textures of this format support every KlyTextureUsage in `usage`
 * (e.g. BCn formats need the device's block-compression feature). */
bool kly_rhi_format_supported(KlyRhi *rhi, KlyFormat format, uint32_t usage);
/* Whether textures of the format (optimal tiling) can be a blit source or
 * destination (kly_cmd_blit_texture). */
bool kly_rhi_format_blits(KlyRhi *rhi, KlyFormat format, bool as_dst);
void kly_rhi_texture_destroy(KlyRhi *rhi, KlyTexture texture);
/* The descriptor the texture was created with (name not kept). NULL if stale. */
const KlyTextureDesc *kly_rhi_texture_desc(KlyRhi *rhi, KlyTexture texture);
/* Sampled-texture heap index, or KLY_BINDLESS_NONE. */
uint32_t kly_rhi_texture_bindless(KlyRhi *rhi, KlyTexture texture);
/* Storage-image heap index of one mip level, or KLY_BINDLESS_NONE. */
uint32_t kly_rhi_texture_storage_bindless(KlyRhi *rhi, KlyTexture texture, uint32_t mip);

typedef enum KlyFilter { KLY_FILTER_LINEAR, KLY_FILTER_NEAREST } KlyFilter;
typedef enum KlyAddress {
    KLY_ADDRESS_REPEAT,
    KLY_ADDRESS_CLAMP,
    KLY_ADDRESS_MIRROR,
    KLY_ADDRESS_BORDER, /* transparent black */
} KlyAddress;

/* Comparison: NONE disables the test (depth) or comparison (samplers). */
typedef enum KlyCompare {
    KLY_COMPARE_NONE,
    KLY_COMPARE_NEVER,
    KLY_COMPARE_LESS,
    KLY_COMPARE_EQUAL,
    KLY_COMPARE_LESS_EQUAL,
    KLY_COMPARE_GREATER,
    KLY_COMPARE_NOT_EQUAL,
    KLY_COMPARE_GREATER_EQUAL,
    KLY_COMPARE_ALWAYS,
} KlyCompare;

typedef enum KlyReduction { KLY_REDUCTION_NONE, KLY_REDUCTION_MIN, KLY_REDUCTION_MAX } KlyReduction;

typedef struct KlySamplerDesc {
    KlyFilter min_filter, mag_filter, mip_filter;
    KlyAddress address_u, address_v, address_w;
    float max_anisotropy; /* <= 1 disables */
    KlyCompare compare;
    KlyReduction reduction;
    float min_lod, max_lod; /* max_lod 0 = no limit */
    const char *name;
} KlySamplerDesc;

KlySampler kly_rhi_sampler_create(KlyRhi *rhi, const KlySamplerDesc *desc);
void kly_rhi_sampler_destroy(KlyRhi *rhi, KlySampler sampler);
uint32_t kly_rhi_sampler_bindless(KlyRhi *rhi, KlySampler sampler);

/* ---- Pipelines -------------------------------------------------------------- */

typedef struct KlyShaderDesc {
    const uint32_t *code; /* SPIR-V */
    size_t size;          /* bytes */
    const char *entry;    /* NULL = "main" */
} KlyShaderDesc;

/* SPIR-V of an engine shader compiled from shaders/ at build time, by
 * "<file>.<entry>" (see shaders/shaders.zig). NULL if unknown. */
const uint32_t *kly_rhi_embedded_shader(const char *name, size_t *out_size);
/* Source text of a shared engine shader module ("render_common",
 * "kly_material", ...: shaders.zig `sources`), for shaders compiled at
 * runtime against them. Not NUL-terminated; NULL if unknown. */
const char *kly_shader_source(const char *name, size_t *out_size);
static inline KlyShaderDesc kly_shader_embedded(const char *name) {
    KlyShaderDesc d = { 0, 0, 0 };
    d.code = kly_rhi_embedded_shader(name, &d.size);
    return d;
}

typedef struct KlyComputePipelineDesc {
    KlyShaderDesc cs;
    const char *name;
} KlyComputePipelineDesc;

typedef enum KlyTopology {
    KLY_TOPOLOGY_TRIANGLE_LIST,
    KLY_TOPOLOGY_TRIANGLE_STRIP,
    KLY_TOPOLOGY_LINE_LIST,
    KLY_TOPOLOGY_POINT_LIST,
} KlyTopology;

typedef enum KlyCullMode { KLY_CULL_NONE, KLY_CULL_BACK, KLY_CULL_FRONT } KlyCullMode;
typedef enum KlyFrontFace { KLY_FRONT_CCW, KLY_FRONT_CW } KlyFrontFace;
typedef enum KlyBlend {
    KLY_BLEND_OPAQUE,
    KLY_BLEND_ALPHA,
    KLY_BLEND_PREMULTIPLIED,
    KLY_BLEND_ADDITIVE,
} KlyBlend;

typedef struct KlyVertexAttribute {
    uint32_t location, binding;
    KlyFormat format;
    uint32_t offset;
} KlyVertexAttribute;

/* Optional fixed-function vertex input. GPU-driven paths pull vertices from
 * storage buffers and leave this empty. */
typedef struct KlyVertexLayout {
    uint32_t binding_count;
    uint32_t strides[4];
    bool per_instance[4];
    uint32_t attribute_count;
    KlyVertexAttribute attributes[8];
} KlyVertexLayout;

typedef struct KlyGraphicsPipelineDesc {
    KlyShaderDesc vs;
    KlyShaderDesc fs; /* code NULL = depth only */
    KlyVertexLayout vertex;
    KlyTopology topology;
    KlyCullMode cull;
    KlyFrontFace front_face;
    bool wireframe;
    KlyCompare depth_compare; /* NONE = no depth test */
    bool depth_write;
    float depth_bias, depth_bias_slope;
    uint32_t color_count;
    KlyFormat color_formats[KLY_MAX_COLOR_TARGETS];
    KlyBlend blend[KLY_MAX_COLOR_TARGETS];
    KlyFormat depth_format;
    const char *name;
} KlyGraphicsPipelineDesc;

KlyPipeline kly_rhi_compute_pipeline_create(KlyRhi *rhi, const KlyComputePipelineDesc *desc);
KlyPipeline kly_rhi_graphics_pipeline_create(KlyRhi *rhi, const KlyGraphicsPipelineDesc *desc);
void kly_rhi_pipeline_destroy(KlyRhi *rhi, KlyPipeline pipeline);
/* Writes the pipeline cache now (also done by kly_rhi_destroy). */
bool kly_rhi_pipeline_cache_save(KlyRhi *rhi);

/* ---- Commands ------------------------------------------------------------- */

typedef struct KlyBarrier {
    KlyTexture texture; /* set one of texture / buffer; neither = global memory barrier */
    KlyBuffer buffer;
    uint32_t before, after; /* KlyRhiAccess */
    /* Previous contents not needed (layout from UNDEFINED). With before =
     * NONE the barrier still waits for all earlier work on the queue, so
     * reused memory is safe. */
    bool discard;
    /* Textures: mips [base_mip, +mip_count) of layers [base_layer,
     * +layer_count); a count of 0 means "to the last one", so a zeroed
     * range is the whole texture. The other subresources keep their
     * contents and layouts. */
    uint32_t base_mip, mip_count;
    uint32_t base_layer, layer_count;
} KlyBarrier;

typedef enum KlyLoadOp { KLY_LOAD_CLEAR, KLY_LOAD_LOAD, KLY_LOAD_DONT_CARE } KlyLoadOp;
typedef enum KlyStoreOp { KLY_STORE_STORE, KLY_STORE_DONT_CARE } KlyStoreOp;

typedef struct KlyColorAttachment {
    KlyTexture texture;
    KlyLoadOp load;
    KlyStoreOp store;
    float clear[4];
} KlyColorAttachment;

typedef struct KlyDepthAttachment {
    KlyTexture texture; /* null = no depth */
    KlyLoadOp load;
    KlyStoreOp store;
    float clear_depth;
    uint32_t clear_stencil;
    bool read_only;
} KlyDepthAttachment;

typedef struct KlyRect { int32_t x, y; uint32_t width, height; } KlyRect;

typedef struct KlyRenderingDesc {
    uint32_t color_count;
    KlyColorAttachment colors[KLY_MAX_COLOR_TARGETS];
    KlyDepthAttachment depth;
    KlyRect area; /* width 0 = whole first attachment; also sets viewport + scissor */
} KlyRenderingDesc;

void kly_cmd_barriers(KlyCmd *cmd, const KlyBarrier *barriers, uint32_t count);
/* External textures (see "External memory"): hand the image to another
 * process after `before` (to KLY_LAYOUT_GENERAL, ownership released), or take
 * it back for `after` (from KLY_LAYOUT_GENERAL, ownership acquired). */
void kly_cmd_external_release(KlyCmd *cmd, KlyTexture t, uint32_t before);
void kly_cmd_external_acquire(KlyCmd *cmd, KlyTexture t, uint32_t after);
void kly_cmd_begin_rendering(KlyCmd *cmd, const KlyRenderingDesc *desc);
void kly_cmd_end_rendering(KlyCmd *cmd);
void kly_cmd_set_viewport(KlyCmd *cmd, float x, float y, float w, float h, float min_depth,
                          float max_depth);
void kly_cmd_set_scissor(KlyCmd *cmd, KlyRect rect);
void kly_cmd_bind_pipeline(KlyCmd *cmd, KlyPipeline pipeline);
void kly_cmd_push_constants(KlyCmd *cmd, const void *data, uint32_t size, uint32_t offset);
void kly_cmd_bind_index_buffer(KlyCmd *cmd, KlyBuffer buffer, uint64_t offset, bool u16);
void kly_cmd_bind_vertex_buffer(KlyCmd *cmd, uint32_t binding, KlyBuffer buffer, uint64_t offset);
void kly_cmd_draw(KlyCmd *cmd, uint32_t vertex_count, uint32_t instance_count,
                  uint32_t first_vertex, uint32_t first_instance);
void kly_cmd_draw_indexed(KlyCmd *cmd, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
/* Arguments are KlyDrawIndexedIndirect records. */
void kly_cmd_draw_indexed_indirect(KlyCmd *cmd, KlyBuffer args, uint64_t offset,
                                   uint32_t draw_count, uint32_t stride);
void kly_cmd_draw_indexed_indirect_count(KlyCmd *cmd, KlyBuffer args, uint64_t offset,
                                         KlyBuffer count, uint64_t count_offset,
                                         uint32_t max_draws, uint32_t stride);
void kly_cmd_dispatch(KlyCmd *cmd, uint32_t x, uint32_t y, uint32_t z);
void kly_cmd_dispatch_indirect(KlyCmd *cmd, KlyBuffer args, uint64_t offset);
void kly_cmd_copy_buffer(KlyCmd *cmd, KlyBuffer src, uint64_t src_offset, KlyBuffer dst,
                         uint64_t dst_offset, uint64_t size);
/* Whole mip level of one layer; tightly packed. Texture must be in TRANSFER_WRITE. */
void kly_cmd_copy_buffer_to_texture(KlyCmd *cmd, KlyBuffer src, uint64_t src_offset,
                                    KlyTexture dst, uint32_t mip, uint32_t layer);
/* Mip 0 of layer 0 into another texture of the same size and format
 * (src in TRANSFER_READ, dst in TRANSFER_WRITE). */
void kly_cmd_copy_texture(KlyCmd *cmd, KlyTexture src, KlyTexture dst);
/* Mip 0 of layer 0 into a colour texture of the same size and any colour
 * format, converting each texel (channel order, sRGB decode and encode,
 * bit depth; nearest, no scaling). src in TRANSFER_READ, dst in
 * TRANSFER_WRITE; both formats need blit support (kly_rhi_format_blits). */
void kly_cmd_blit_texture(KlyCmd *cmd, KlyTexture src, KlyTexture dst);
/* Texture must be in TRANSFER_READ. */
void kly_cmd_copy_texture_to_buffer(KlyCmd *cmd, KlyTexture src, uint32_t mip, uint32_t layer,
                                    KlyBuffer dst, uint64_t dst_offset);
void kly_cmd_fill_buffer(KlyCmd *cmd, KlyBuffer buffer, uint64_t offset, uint64_t size,
                         uint32_t value);
/* Copies data through this frame's staging ring. */
bool kly_cmd_upload_buffer(KlyCmd *cmd, KlyBuffer dst, uint64_t dst_offset, const void *data,
                           uint64_t size);
bool kly_cmd_upload_texture(KlyCmd *cmd, KlyTexture dst, uint32_t mip, uint32_t layer,
                            const void *data, uint64_t size);
/* A rectangle of one mip level of one layer (uncompressed 2D formats), rows
 * `row_bytes` apart in `data`; the rest of the texture keeps its contents.
 * Texture must be in TRANSFER_WRITE. */
bool kly_cmd_upload_texture_region(KlyCmd *cmd, KlyTexture dst, uint32_t mip, uint32_t layer, KlyRect rect,
                                   const void *data, uint64_t row_bytes);
void kly_cmd_begin_label(KlyCmd *cmd, const char *name);
void kly_cmd_end_label(KlyCmd *cmd);
/* GPU timing scopes (timestamp queries); nest freely. `name` must outlive the
 * frame (string literal or interned). */
void kly_cmd_profile_begin(KlyCmd *cmd, const char *name);
void kly_cmd_profile_end(KlyCmd *cmd);

typedef struct KlyDrawIndexedIndirect {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t vertex_offset;
    uint32_t first_instance;
} KlyDrawIndexedIndirect;

typedef struct KlyDispatchIndirect { uint32_t x, y, z; } KlyDispatchIndirect;

/* ---- Blocking transfers (loading and tests) ------------------------------- */

bool kly_rhi_upload_buffer_now(KlyRhi *rhi, KlyBuffer dst, uint64_t offset, const void *data,
                               uint64_t size);
/* Replaces one subresource (mip, layer) and leaves it in `final_access`;
 * the other mips and layers keep their contents and layouts. The first
 * upload into a texture brings all of it into `final_access`. */
bool kly_rhi_upload_texture_now(KlyRhi *rhi, KlyTexture dst, uint32_t mip, uint32_t layer,
                                const void *data, uint64_t size, uint32_t final_access);
/* Mips [0, count) of layer 0 in one submission (each one tightly packed),
 * leaving them in `final_access` (like kly_rhi_upload_texture_now: other
 * subresources keep theirs, except on the first upload). */
bool kly_rhi_upload_texture_mips_now(KlyRhi *rhi, KlyTexture dst, const void *const *data, const uint64_t *sizes,
                                     uint32_t count, uint32_t final_access);
/* A rectangle of one mip level (uncompressed formats; rows `row_bytes`
 * apart), keeping the rest of the texture. `access` is the texture's
 * current access; it is left in `final_access`. */
bool kly_rhi_upload_texture_region_now(KlyRhi *rhi, KlyTexture dst, uint32_t mip, uint32_t layer, KlyRect rect,
                                       const void *data, uint64_t row_bytes, uint32_t access, uint32_t final_access);
bool kly_rhi_readback_buffer_now(KlyRhi *rhi, KlyBuffer src, uint64_t offset, void *out,
                                 uint64_t size);
/* `access` is the texture's current access; it is restored afterwards. */
bool kly_rhi_readback_texture_now(KlyRhi *rhi, KlyTexture src, uint32_t mip, uint32_t layer,
                                  uint32_t access, void *out, uint64_t size);

/* ---- Profiling ------------------------------------------------------------- */

typedef struct KlyGpuScope {
    const char *name;
    uint32_t depth;
    uint32_t queue; /* KlyQueue */
    double ms;
} KlyGpuScope;

/* Scopes of the most recently completed frame, in recording order. */
uint32_t kly_rhi_gpu_scopes(KlyRhi *rhi, KlyGpuScope *out, uint32_t max);

/* ---- Swapchain --------------------------------------------------------------
 * Window handles come from the platform layer. With SDL3, read them from
 * SDL_GetWindowProperties(window):
 *   Win32:   display = SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER,
 *            window  = SDL_PROP_WINDOW_WIN32_HWND_POINTER
 *   X11:     display = SDL_PROP_WINDOW_X11_DISPLAY_POINTER,
 *            window_id = SDL_PROP_WINDOW_X11_WINDOW_NUMBER
 *   Wayland: display = SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER,
 *            window  = SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER
 *   macOS:   window  = SDL_Metal_GetLayer(SDL_Metal_CreateView(window)) */

typedef struct KlyNativeWindow {
    KlyWindowSystem system;
    void *display;      /* HINSTANCE, Display *, xcb_connection_t *, wl_display * */
    void *window;       /* HWND, wl_surface *, CAMetalLayer * */
    uint64_t window_id; /* X11 Window / xcb_window_t */
} KlyNativeWindow;

typedef struct KlySwapchainDesc {
    KlyNativeWindow window;
    uint32_t width, height;
    bool vsync;
    bool srgb; /* prefer an sRGB format */
} KlySwapchainDesc;

KlySwapchain *kly_rhi_swapchain_create(KlyRhi *rhi, const KlySwapchainDesc *desc);
void kly_rhi_swapchain_destroy(KlyRhi *rhi, KlySwapchain *sc);
/* Rebuilds the swapchain at a new size. On failure the previous swapchain,
 * its images, format and size stay as they were (try again later). */
bool kly_rhi_swapchain_resize(KlyRhi *rhi, KlySwapchain *sc, uint32_t width, uint32_t height);
/* Present mode: vsync = FIFO; otherwise MAILBOX, else IMMEDIATE when the
 * surface has them. Rebuilds the swapchain when it changes (state kept on
 * failure, like a resize). kly_rhi_swapchain_vsync reports the mode in use;
 * kly_rhi_swapchain_vsync_optional whether the surface has a mode without
 * vsync at all (some, like GDI presentation on Windows, only have FIFO). */
bool kly_rhi_swapchain_set_vsync(KlyRhi *rhi, KlySwapchain *sc, bool vsync);
bool kly_rhi_swapchain_vsync(const KlySwapchain *sc);
bool kly_rhi_swapchain_vsync_optional(const KlySwapchain *sc);
KlyFormat kly_rhi_swapchain_format(const KlySwapchain *sc);
/* The image to render this frame, in access NONE (contents undefined); null
 * when the swapchain is out of date (resize and retry). */
KlyTexture kly_rhi_swapchain_acquire(KlyRhi *rhi, KlySwapchain *sc);
/* The image must be in KLY_RHI_ACCESS_PRESENT, with a submit that named this swapchain. */
bool kly_rhi_swapchain_present(KlyRhi *rhi, KlySwapchain *sc);

KLY_EXTERN_C_END

#endif
