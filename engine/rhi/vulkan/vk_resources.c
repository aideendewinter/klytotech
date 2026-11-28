/* Vulkan backend: buffers, textures, samplers, bindless slots, deferred destruction. */
#include "vk_internal.h"

static const VkFormat g_vk_formats[KLY_FORMAT_COUNT] = {
    [KLY_FORMAT_UNDEFINED] = VK_FORMAT_UNDEFINED,
    [KLY_FORMAT_R8_UNORM] = VK_FORMAT_R8_UNORM,
    [KLY_FORMAT_RG8_UNORM] = VK_FORMAT_R8G8_UNORM,
    [KLY_FORMAT_RGBA8_UNORM] = VK_FORMAT_R8G8B8A8_UNORM,
    [KLY_FORMAT_RGBA8_SRGB] = VK_FORMAT_R8G8B8A8_SRGB,
    [KLY_FORMAT_BGRA8_UNORM] = VK_FORMAT_B8G8R8A8_UNORM,
    [KLY_FORMAT_BGRA8_SRGB] = VK_FORMAT_B8G8R8A8_SRGB,
    [KLY_FORMAT_RGB10A2_UNORM] = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    [KLY_FORMAT_R11G11B10_FLOAT] = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
    [KLY_FORMAT_R16_FLOAT] = VK_FORMAT_R16_SFLOAT,
    [KLY_FORMAT_RG16_FLOAT] = VK_FORMAT_R16G16_SFLOAT,
    [KLY_FORMAT_RGBA16_FLOAT] = VK_FORMAT_R16G16B16A16_SFLOAT,
    [KLY_FORMAT_R32_FLOAT] = VK_FORMAT_R32_SFLOAT,
    [KLY_FORMAT_RG32_FLOAT] = VK_FORMAT_R32G32_SFLOAT,
    [KLY_FORMAT_RGB32_FLOAT] = VK_FORMAT_R32G32B32_SFLOAT,
    [KLY_FORMAT_RGBA32_FLOAT] = VK_FORMAT_R32G32B32A32_SFLOAT,
    [KLY_FORMAT_R32_UINT] = VK_FORMAT_R32_UINT,
    [KLY_FORMAT_RG32_UINT] = VK_FORMAT_R32G32_UINT,
    [KLY_FORMAT_RGBA32_UINT] = VK_FORMAT_R32G32B32A32_UINT,
    [KLY_FORMAT_D32_FLOAT] = VK_FORMAT_D32_SFLOAT,
    [KLY_FORMAT_D24_UNORM_S8_UINT] = VK_FORMAT_D24_UNORM_S8_UINT,
    [KLY_FORMAT_D32_FLOAT_S8_UINT] = VK_FORMAT_D32_SFLOAT_S8_UINT,
    [KLY_FORMAT_BC1_RGBA_UNORM] = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
    [KLY_FORMAT_BC1_RGBA_SRGB] = VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
    [KLY_FORMAT_BC3_UNORM] = VK_FORMAT_BC3_UNORM_BLOCK,
    [KLY_FORMAT_BC3_SRGB] = VK_FORMAT_BC3_SRGB_BLOCK,
    [KLY_FORMAT_BC5_UNORM] = VK_FORMAT_BC5_UNORM_BLOCK,
    [KLY_FORMAT_BC7_UNORM] = VK_FORMAT_BC7_UNORM_BLOCK,
    [KLY_FORMAT_BC7_SRGB] = VK_FORMAT_BC7_SRGB_BLOCK,
    [KLY_FORMAT_BC4_UNORM] = VK_FORMAT_BC4_UNORM_BLOCK,
    [KLY_FORMAT_BC6H_UFLOAT] = VK_FORMAT_BC6H_UFLOAT_BLOCK,
};

VkFormat vk_format(KlyFormat f) {
    return (unsigned)f < KLY_FORMAT_COUNT ? g_vk_formats[f] : VK_FORMAT_UNDEFINED;
}

KlyFormat vk_format_from_vk(VkFormat f) {
    for (int i = 0; i < KLY_FORMAT_COUNT; i++) {
        if (g_vk_formats[i] == f) return (KlyFormat)i;
    }
    return KLY_FORMAT_UNDEFINED;
}

/* ---- Sharing ------------------------------------------------------------ */

static void set_sharing(const KlyRhi *rhi, VkSharingMode *mode, uint32_t *count, const uint32_t **fams) {
    if (rhi->family_count > 1) {
        *mode = VK_SHARING_MODE_CONCURRENT;
        *count = rhi->family_count;
        *fams = rhi->families;
    } else {
        *mode = VK_SHARING_MODE_EXCLUSIVE;
        *count = 0;
        *fams = NULL;
    }
}

/* ---- Bindless writes ------------------------------------------------------- */

static uint32_t heap_alloc(KlyRhi *rhi, uint32_t binding) {
    kly_mutex_lock(&rhi->heap_lock);
    uint32_t s = rhi_slots_alloc(&rhi->slots[binding]);
    kly_mutex_unlock(&rhi->heap_lock);
    if (s == KLY_BINDLESS_NONE) kly_log_error("rhi: bindless heap binding %u is full", binding);
    return s;
}

static void heap_release(KlyRhi *rhi, uint32_t binding, uint32_t slot) {
    if (slot == KLY_BINDLESS_NONE) return;
    kly_mutex_lock(&rhi->heap_lock);
    rhi_slots_release(&rhi->slots[binding], slot);
    kly_mutex_unlock(&rhi->heap_lock);
}

static void heap_write(KlyRhi *rhi, uint32_t binding, uint32_t slot, const VkDescriptorImageInfo *img,
                       const VkDescriptorBufferInfo *buf) {
    static const VkDescriptorType types[VK_BIND_COUNT] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
    };
    VkWriteDescriptorSet w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = rhi->heap,
        .dstBinding = binding,
        .dstArrayElement = slot,
        .descriptorCount = 1,
        .descriptorType = types[binding],
        .pImageInfo = img,
        .pBufferInfo = buf,
    };
    kly_mutex_lock(&rhi->heap_lock);
    vkUpdateDescriptorSets(rhi->device, 1, &w, 0, NULL);
    kly_mutex_unlock(&rhi->heap_lock);
}

/* ---- Deferred destruction --------------------------------------------------- */

void vk_defer(KlyRhi *rhi, const VkDeferred *d) {
    kly_mutex_lock(&rhi->res_lock);
    VkDeferred e = *d;
    e.frame = rhi->frame_index;
    kly_vec_push(&rhi->deferred, e);
    kly_mutex_unlock(&rhi->res_lock);
}

static void destroy_buffer_now(KlyRhi *rhi, VkBufferRes *b) {
    heap_release(rhi, VK_BIND_BUFFERS, b->bindless);
    if (b->alloc) vmaDestroyBuffer(rhi->vma, b->buffer, b->alloc);
    else if (b->buffer) vkDestroyBuffer(rhi->device, b->buffer, NULL);
}

static void destroy_texture_now(KlyRhi *rhi, VkTextureRes *t) {
    heap_release(rhi, VK_BIND_TEXTURES, t->bindless);
    for (uint32_t m = 0; m < VK_MAX_MIPS; m++) {
        heap_release(rhi, VK_BIND_STORAGE_IMAGES, t->storage_bindless[m]);
        if (t->mip_views[m]) vkDestroyImageView(rhi->device, t->mip_views[m], NULL);
    }
    if (t->view) vkDestroyImageView(rhi->device, t->view, NULL);
    if (t->owns_image) {
        if (t->alloc) vmaDestroyImage(rhi->vma, t->image, t->alloc);
        else vkDestroyImage(rhi->device, t->image, NULL);
    }
    if (t->external) vkFreeMemory(rhi->device, t->external, NULL);
}

static void destroy_deferred(KlyRhi *rhi, VkDeferred *d) {
    switch (d->kind) {
    case VK_DEFER_BUFFER: destroy_buffer_now(rhi, &d->u.buffer); break;
    case VK_DEFER_TEXTURE: destroy_texture_now(rhi, &d->u.texture); break;
    case VK_DEFER_SAMPLER:
        heap_release(rhi, VK_BIND_SAMPLERS, d->u.sampler.bindless);
        vkDestroySampler(rhi->device, d->u.sampler.sampler, NULL);
        break;
    case VK_DEFER_PIPELINE: vkDestroyPipeline(rhi->device, d->u.pipeline.pipeline, NULL); break;
    case VK_DEFER_MEMORY: vmaFreeMemory(rhi->vma, d->u.memory); break;
    }
}

void vk_release_deferred(KlyRhi *rhi, uint64_t completed_frame) {
    kly_mutex_lock(&rhi->res_lock);
    uint32_t keep = 0;
    for (uint32_t i = 0; i < rhi->deferred.len; i++) {
        VkDeferred *d = &rhi->deferred.data[i];
        /* Resources before memory: aliased resources must die before their heap. */
        if (d->frame < completed_frame && d->kind != VK_DEFER_MEMORY) destroy_deferred(rhi, d);
        else rhi->deferred.data[keep++] = *d;
    }
    rhi->deferred.len = keep;
    keep = 0;
    for (uint32_t i = 0; i < rhi->deferred.len; i++) {
        VkDeferred *d = &rhi->deferred.data[i];
        if (d->frame < completed_frame) destroy_deferred(rhi, d);
        else rhi->deferred.data[keep++] = *d;
    }
    rhi->deferred.len = keep;
    kly_mutex_unlock(&rhi->res_lock);
}

void vk_destroy_all_resources(KlyRhi *rhi) {
    uint32_t cur = 0, id;
    const char *kinds[] = { "buffer", "texture", "sampler", "pipeline" };
    uint32_t counts[4];
    kly_rhi_live_counts(rhi, counts);
    for (int k = 0; k < 4; k++) {
        if (counts[k]) kly_log_warn("rhi: %u %s(s) still alive at shutdown", counts[k], kinds[k]);
    }
    VkBufferRes *b;
    while ((b = rhi_pool_next(&rhi->buffers, &cur, &id))) destroy_buffer_now(rhi, b);
    cur = 0;
    VkTextureRes *t;
    while ((t = rhi_pool_next(&rhi->textures, &cur, &id))) destroy_texture_now(rhi, t);
    cur = 0;
    VkSamplerRes *s;
    while ((s = rhi_pool_next(&rhi->samplers, &cur, &id))) vkDestroySampler(rhi->device, s->sampler, NULL);
    cur = 0;
    VkPipelineRes *p;
    while ((p = rhi_pool_next(&rhi->pipelines, &cur, &id))) vkDestroyPipeline(rhi->device, p->pipeline, NULL);
}

/* ---- Lookup ---------------------------------------------------------------------- */

VkBufferRes *vk_buffer(KlyRhi *rhi, KlyBuffer b) { return rhi_pool_get(&rhi->buffers, b.id); }
VkTextureRes *vk_texture(KlyRhi *rhi, KlyTexture t) { return rhi_pool_get(&rhi->textures, t.id); }
VkPipelineRes *vk_pipeline(KlyRhi *rhi, KlyPipeline p) { return rhi_pool_get(&rhi->pipelines, p.id); }

/* ---- Buffers ------------------------------------------------------------------------ */

static VkBufferUsageFlags buffer_usage(uint32_t u) {
    VkBufferUsageFlags f = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (u & KLY_BUFFER_VERTEX) f |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (u & KLY_BUFFER_INDEX) f |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (u & KLY_BUFFER_UNIFORM) f |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (u & KLY_BUFFER_STORAGE) f |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (u & KLY_BUFFER_INDIRECT) f |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    return f;
}

static void buffer_create_info(const KlyRhi *rhi, const KlyBufferDesc *d, VkBufferCreateInfo *bci) {
    *bci = (VkBufferCreateInfo){
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = d->size,
        .usage = buffer_usage(d->usage),
    };
    set_sharing(rhi, &bci->sharingMode, &bci->queueFamilyIndexCount, &bci->pQueueFamilyIndices);
}

static KlyBuffer buffer_register(KlyRhi *rhi, VkBufferRes *src, const char *name) {
    if (src->usage & KLY_BUFFER_STORAGE) {
        src->bindless = heap_alloc(rhi, VK_BIND_BUFFERS);
        if (src->bindless != KLY_BINDLESS_NONE) {
            VkDescriptorBufferInfo bi = { src->buffer, 0, VK_WHOLE_SIZE };
            heap_write(rhi, VK_BIND_BUFFERS, src->bindless, NULL, &bi);
        }
    } else {
        src->bindless = KLY_BINDLESS_NONE;
    }
    vk_set_name(rhi, VK_OBJECT_TYPE_BUFFER, (uint64_t)src->buffer, name);
    kly_mutex_lock(&rhi->res_lock);
    VkBufferRes *res;
    uint32_t id = rhi_pool_alloc(&rhi->buffers, (void **)&res);
    *res = *src;
    kly_mutex_unlock(&rhi->res_lock);
    return (KlyBuffer){ id };
}

KlyBuffer kly_rhi_buffer_create(KlyRhi *rhi, const KlyBufferDesc *d) {
    if (!d || d->size == 0) return (KlyBuffer){ 0 };
    VkBufferCreateInfo bci;
    buffer_create_info(rhi, d, &bci);
    VmaAllocationCreateInfo aci = { .usage = VMA_MEMORY_USAGE_AUTO };
    if (d->memory == KLY_MEMORY_UPLOAD) {
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        aci.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    } else if (d->memory == KLY_MEMORY_READBACK) {
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        aci.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    } else {
        aci.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }
    VkBufferRes r = { .size = d->size, .usage = d->usage, .memory = d->memory };
    VmaAllocationInfo info;
    VkResult vr = vmaCreateBuffer(rhi->vma, &bci, &aci, &r.buffer, &r.alloc, &info);
    if (vr != VK_SUCCESS) {
        kly_log_error("rhi: buffer '%s' (%llu bytes) creation failed (%d)", d->name ? d->name : "",
                      (unsigned long long)d->size, (int)vr);
        return (KlyBuffer){ 0 };
    }
    r.mapped = d->memory != KLY_MEMORY_GPU ? info.pMappedData : NULL;
    return buffer_register(rhi, &r, d->name);
}

KlyBuffer vk_buffer_create_aliased(KlyRhi *rhi, const KlyBufferDesc *d, VmaAllocation memory, uint64_t offset) {
    VkBufferCreateInfo bci;
    buffer_create_info(rhi, d, &bci);
    VkBufferRes r = { .size = d->size, .usage = d->usage, .memory = KLY_MEMORY_GPU };
    if (vmaCreateAliasingBuffer2(rhi->vma, memory, offset, &bci, &r.buffer) != VK_SUCCESS) return (KlyBuffer){ 0 };
    return buffer_register(rhi, &r, d->name);
}

bool vk_buffer_requirements(KlyRhi *rhi, const KlyBufferDesc *d, VkMemoryRequirements *out) {
    VkBufferCreateInfo bci;
    buffer_create_info(rhi, d, &bci);
    VkDeviceBufferMemoryRequirements req = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS,
        .pCreateInfo = &bci,
    };
    VkMemoryRequirements2 mr = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
    vkGetDeviceBufferMemoryRequirements(rhi->device, &req, &mr);
    *out = mr.memoryRequirements;
    return true;
}

void kly_rhi_buffer_destroy(KlyRhi *rhi, KlyBuffer b) {
    if (!b.id) return;
    kly_mutex_lock(&rhi->res_lock);
    VkBufferRes *r = rhi_pool_get(&rhi->buffers, b.id);
    VkDeferred d = { .kind = VK_DEFER_BUFFER };
    bool ok = r != NULL;
    if (ok) {
        d.u.buffer = *r;
        rhi_pool_release(&rhi->buffers, b.id);
    }
    kly_mutex_unlock(&rhi->res_lock);
    if (ok) vk_defer(rhi, &d);
    else kly_log_warn("rhi: destroying a stale buffer handle %08x", b.id);
}

void *kly_rhi_buffer_map(KlyRhi *rhi, KlyBuffer b) {
    VkBufferRes *r = vk_buffer(rhi, b);
    return r ? r->mapped : NULL;
}

uint64_t kly_rhi_buffer_size(KlyRhi *rhi, KlyBuffer b) {
    VkBufferRes *r = vk_buffer(rhi, b);
    return r ? r->size : 0;
}

uint32_t kly_rhi_buffer_bindless(KlyRhi *rhi, KlyBuffer b) {
    VkBufferRes *r = vk_buffer(rhi, b);
    return r ? r->bindless : KLY_BINDLESS_NONE;
}

/* ---- Textures -------------------------------------------------------------------------- */

static void texture_create_info(const KlyRhi *rhi, const KlyTextureDesc *d, VkImageCreateInfo *ici) {
    KlyFormatInfo fi = kly_format_info(d->format);
    VkImageUsageFlags u = 0;
    if (d->usage & KLY_TEXTURE_SAMPLED) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (d->usage & KLY_TEXTURE_STORAGE) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (d->usage & KLY_TEXTURE_COLOR_TARGET) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (d->usage & KLY_TEXTURE_DEPTH_TARGET) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (d->usage & KLY_TEXTURE_TRANSFER_SRC) u |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (d->usage & KLY_TEXTURE_TRANSFER_DST) u |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    (void)fi;
    uint32_t layers = d->depth_or_layers ? d->depth_or_layers : 1;
    *ici = (VkImageCreateInfo){
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = d->type == KLY_TEXTURE_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
        .imageType = d->type == KLY_TEXTURE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = vk_format(d->format),
        .extent = { d->width, d->height, d->type == KLY_TEXTURE_3D ? layers : 1 },
        .mipLevels = d->mip_levels ? d->mip_levels : 1,
        .arrayLayers = d->type == KLY_TEXTURE_3D ? 1 : layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = u,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    set_sharing(rhi, &ici->sharingMode, &ici->queueFamilyIndexCount, &ici->pQueueFamilyIndices);
}

bool kly_rhi_format_supported(KlyRhi *rhi, KlyFormat format, uint32_t usage) {
    VkFormat vf = vk_format(format);
    if (vf == VK_FORMAT_UNDEFINED) return false;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(rhi->phys, vf, &fp);
    VkFormatFeatureFlags have = fp.optimalTilingFeatures, need = 0;
    if (usage & KLY_TEXTURE_SAMPLED) need |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (usage & KLY_TEXTURE_STORAGE) need |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if (usage & KLY_TEXTURE_COLOR_TARGET) need |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (usage & KLY_TEXTURE_DEPTH_TARGET) need |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (usage & KLY_TEXTURE_TRANSFER_SRC) need |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if (usage & KLY_TEXTURE_TRANSFER_DST) need |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    /* Block-compressed formats also need the device feature enabled. */
    if (kly_format_info(format).compressed && !rhi->bc_enabled) return false;
    return have != 0 && (have & need) == need;
}

bool kly_rhi_format_blits(KlyRhi *rhi, KlyFormat format, bool as_dst) {
    VkFormat vf = vk_format(format);
    if (vf == VK_FORMAT_UNDEFINED) return false;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(rhi->phys, vf, &fp);
    VkFormatFeatureFlags need = as_dst ? VK_FORMAT_FEATURE_BLIT_DST_BIT : VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    return (fp.optimalTilingFeatures & need) == need;
}

static bool texture_desc_valid(const KlyTextureDesc *d) {
    if (!d || d->width == 0 || d->height == 0 || vk_format(d->format) == VK_FORMAT_UNDEFINED) return false;
    if ((d->mip_levels ? d->mip_levels : 1) > VK_MAX_MIPS) return false;
    return d->usage != 0;
}

static VkImageViewType view_type(const KlyTextureDesc *d) {
    switch (d->type) {
    case KLY_TEXTURE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case KLY_TEXTURE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case KLY_TEXTURE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static bool texture_finish(KlyRhi *rhi, VkTextureRes *t) {
    const KlyTextureDesc *d = &t->desc;
    KlyFormatInfo fi = kly_format_info(d->format);
    t->format = vk_format(d->format);
    t->aspect = fi.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    if (fi.stencil) t->aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    uint32_t mips = d->mip_levels ? d->mip_levels : 1;
    uint32_t layers = d->type == KLY_TEXTURE_3D ? 1 : (d->depth_or_layers ? d->depth_or_layers : 1);
    t->bindless = KLY_BINDLESS_NONE;
    for (uint32_t m = 0; m < VK_MAX_MIPS; m++) t->storage_bindless[m] = KLY_BINDLESS_NONE;
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = t->image,
        .viewType = view_type(d),
        .format = t->format,
        /* Sampled depth views see depth only. */
        .subresourceRange = { fi.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers },
    };
    if (vkCreateImageView(rhi->device, &vci, NULL, &t->view) != VK_SUCCESS) return false;
    vk_set_name(rhi, VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)t->view, d->name);
    if (d->usage & KLY_TEXTURE_SAMPLED) {
        t->bindless = heap_alloc(rhi, VK_BIND_TEXTURES);
        if (t->bindless != KLY_BINDLESS_NONE) {
            /* READ_ONLY_OPTIMAL covers both sampled colour and read-only depth. */
            VkDescriptorImageInfo ii = { .imageView = t->view, .imageLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL };
            heap_write(rhi, VK_BIND_TEXTURES, t->bindless, &ii, NULL);
        }
    }
    if (d->usage & KLY_TEXTURE_STORAGE) {
        for (uint32_t m = 0; m < mips; m++) {
            VkImageViewCreateInfo mv = vci;
            mv.viewType = d->type == KLY_TEXTURE_3D ? VK_IMAGE_VIEW_TYPE_3D
                          : layers > 1               ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                     : VK_IMAGE_VIEW_TYPE_2D;
            mv.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, m, 1, 0, layers };
            if (vkCreateImageView(rhi->device, &mv, NULL, &t->mip_views[m]) != VK_SUCCESS) return false;
            t->storage_bindless[m] = heap_alloc(rhi, VK_BIND_STORAGE_IMAGES);
            if (t->storage_bindless[m] != KLY_BINDLESS_NONE) {
                VkDescriptorImageInfo ii = { .imageView = t->mip_views[m], .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
                heap_write(rhi, VK_BIND_STORAGE_IMAGES, t->storage_bindless[m], &ii, NULL);
            }
        }
    }
    vk_set_name(rhi, VK_OBJECT_TYPE_IMAGE, (uint64_t)t->image, d->name);
    return true;
}

static KlyTexture texture_register(KlyRhi *rhi, VkTextureRes *src) {
    src->desc.name = NULL;
    if (!src->desc.depth_or_layers) src->desc.depth_or_layers = 1;
    if (!src->desc.mip_levels) src->desc.mip_levels = 1;
    kly_mutex_lock(&rhi->res_lock);
    VkTextureRes *res;
    uint32_t id = rhi_pool_alloc(&rhi->textures, (void **)&res);
    *res = *src;
    kly_mutex_unlock(&rhi->res_lock);
    return (KlyTexture){ id };
}

KlyTexture kly_rhi_texture_create(KlyRhi *rhi, const KlyTextureDesc *d) {
    if (!texture_desc_valid(d)) {
        kly_log_error("rhi: invalid texture description '%s'", d && d->name ? d->name : "");
        return (KlyTexture){ 0 };
    }
    VkImageCreateInfo ici;
    texture_create_info(rhi, d, &ici);
    VmaAllocationCreateInfo aci = { .usage = VMA_MEMORY_USAGE_AUTO, .preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT };
    if (d->usage & (KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_DEPTH_TARGET))
        aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VkTextureRes t = { .desc = *d, .owns_image = true };
    VkResult vr = vmaCreateImage(rhi->vma, &ici, &aci, &t.image, &t.alloc, NULL);
    if (vr != VK_SUCCESS) {
        kly_log_error("rhi: texture '%s' creation failed (%d)", d->name ? d->name : "", (int)vr);
        return (KlyTexture){ 0 };
    }
    if (!texture_finish(rhi, &t)) {
        destroy_texture_now(rhi, &t);
        return (KlyTexture){ 0 };
    }
    return texture_register(rhi, &t);
}

/* ---- External memory ---- */

#if defined(_WIN32)
#define EXT_HANDLE_TYPE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT
/* VK_KHR_external_memory_win32 without <windows.h> (vulkan_win32.h needs it):
 * the structures as the specification lays them out. */
typedef struct ExtWin32Import {
    VkStructureType sType;
    const void *pNext;
    VkExternalMemoryHandleTypeFlagBits handleType;
    void *handle;
    const wchar_t *name;
} ExtWin32Import;
typedef struct ExtWin32Get {
    VkStructureType sType;
    const void *pNext;
    VkDeviceMemory memory;
    VkExternalMemoryHandleTypeFlagBits handleType;
} ExtWin32Get;
typedef VkResult(VKAPI_PTR *GetWin32HandleFn)(VkDevice, const ExtWin32Get *, void **);
__declspec(dllimport) int __stdcall CloseHandle(void *);
#else
#include <unistd.h>
#define EXT_HANDLE_TYPE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
#endif

/* An exclusive (graphics queue) image with external memory, unbound. */
static VkImage external_image(KlyRhi *rhi, const KlyTextureDesc *d) {
    VkImageCreateInfo ici;
    texture_create_info(rhi, d, &ici);
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.queueFamilyIndexCount = 0;
    ici.pQueueFamilyIndices = NULL;
    VkExternalMemoryImageCreateInfo ext = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                            .handleTypes = EXT_HANDLE_TYPE };
    ici.pNext = &ext;
    VkImage image = VK_NULL_HANDLE;
    if (vkCreateImage(rhi->device, &ici, NULL, &image) != VK_SUCCESS) return VK_NULL_HANDLE;
    return image;
}

static KlyTexture external_finish(KlyRhi *rhi, const KlyTextureDesc *d, VkImage image, VkDeviceMemory mem) {
    VkTextureRes t = { .desc = *d, .image = image, .owns_image = true, .external = mem };
    if (vkBindImageMemory(rhi->device, image, mem, 0) != VK_SUCCESS || !texture_finish(rhi, &t)) {
        destroy_texture_now(rhi, &t);
        return (KlyTexture){ 0 };
    }
    return texture_register(rhi, &t);
}

KlyTexture kly_rhi_texture_create_exportable(KlyRhi *rhi, const KlyTextureDesc *d, KlyExternalMemory *out) {
    *out = (KlyExternalMemory){ .handle = -1 };
    if (!rhi->external_memory || !texture_desc_valid(d)) return (KlyTexture){ 0 };
    VkImage image = external_image(rhi, d);
    if (!image) return (KlyTexture){ 0 };
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(rhi->device, image, &req);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(rhi->phys, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if (req.memoryTypeBits & (1u << i)) type = i;
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image };
    VkExportMemoryAllocateInfo exp = { .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded,
                                       .handleTypes = EXT_HANDLE_TYPE };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &exp,
                                 .allocationSize = req.size, .memoryTypeIndex = type };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (type == UINT32_MAX || vkAllocateMemory(rhi->device, &mai, NULL, &mem) != VK_SUCCESS) {
        vkDestroyImage(rhi->device, image, NULL);
        kly_log_error("rhi: exportable texture '%s': no memory", d->name ? d->name : "");
        return (KlyTexture){ 0 };
    }
    KlyTexture tex = external_finish(rhi, d, image, mem);
    if (!tex.id) return tex;
#if defined(_WIN32)
    GetWin32HandleFn get = (GetWin32HandleFn)vkGetDeviceProcAddr(rhi->device, "vkGetMemoryWin32HandleKHR");
    ExtWin32Get gi = { .sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, .memory = mem,
                       .handleType = EXT_HANDLE_TYPE };
    void *h = NULL;
    bool ok = get && get(rhi->device, &gi, &h) == VK_SUCCESS;
    out->handle = ok ? (int64_t)(intptr_t)h : -1;
#else
    VkMemoryGetFdInfoKHR gi = { .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = mem,
                                .handleType = EXT_HANDLE_TYPE };
    int fd = -1;
    bool ok = vkGetMemoryFdKHR(rhi->device, &gi, &fd) == VK_SUCCESS;
    out->handle = ok ? fd : -1;
#endif
    if (!ok) {
        kly_log_error("rhi: exporting texture '%s' failed", d->name ? d->name : "");
        kly_rhi_texture_destroy(rhi, tex);
        return (KlyTexture){ 0 };
    }
    out->size = req.size;
    out->memory_type = type;
    return tex;
}

KlyTexture kly_rhi_texture_import(KlyRhi *rhi, const KlyTextureDesc *d, const KlyExternalMemory *m) {
    if (!rhi->external_memory || !texture_desc_valid(d) || !m || m->handle < 0) return (KlyTexture){ 0 };
    VkImage image = external_image(rhi, d);
    if (!image) return (KlyTexture){ 0 };
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(rhi->device, image, &req);
    if (req.size > m->size || !(req.memoryTypeBits & (1u << m->memory_type))) {
        vkDestroyImage(rhi->device, image, NULL);
        kly_log_error("rhi: imported memory doesn't fit texture '%s'", d->name ? d->name : "");
        return (KlyTexture){ 0 };
    }
    VkMemoryDedicatedAllocateInfo ded = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image };
#if defined(_WIN32)
    ExtWin32Import imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, .pNext = &ded,
                           .handleType = EXT_HANDLE_TYPE, .handle = (void *)(intptr_t)m->handle };
#else
    VkImportMemoryFdInfoKHR imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .pNext = &ded,
                                    .handleType = EXT_HANDLE_TYPE, .fd = (int)m->handle };
#endif
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp,
                                 .allocationSize = m->size, .memoryTypeIndex = m->memory_type };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(rhi->device, &mai, NULL, &mem) != VK_SUCCESS) {
        vkDestroyImage(rhi->device, image, NULL);
        kly_log_error("rhi: importing memory for texture '%s' failed", d->name ? d->name : "");
        return (KlyTexture){ 0 };
    }
    return external_finish(rhi, d, image, mem);
}

void kly_rhi_external_close(KlyExternalMemory *m) {
    if (!m || m->handle < 0) return;
#if defined(_WIN32)
    CloseHandle((void *)(intptr_t)m->handle);
#else
    close((int)m->handle);
#endif
    m->handle = -1;
}

KlyTexture vk_texture_create_aliased(KlyRhi *rhi, const KlyTextureDesc *d, VmaAllocation memory, uint64_t offset) {
    if (!texture_desc_valid(d)) return (KlyTexture){ 0 };
    VkImageCreateInfo ici;
    texture_create_info(rhi, d, &ici);
    VkTextureRes t = { .desc = *d, .owns_image = true };
    if (vmaCreateAliasingImage2(rhi->vma, memory, offset, &ici, &t.image) != VK_SUCCESS) return (KlyTexture){ 0 };
    if (!texture_finish(rhi, &t)) {
        destroy_texture_now(rhi, &t);
        return (KlyTexture){ 0 };
    }
    return texture_register(rhi, &t);
}

KlyTexture vk_texture_wrap(KlyRhi *rhi, VkImage image, const KlyTextureDesc *d) {
    VkTextureRes t = { .desc = *d, .image = image, .owns_image = false };
    if (!texture_finish(rhi, &t)) {
        destroy_texture_now(rhi, &t);
        return (KlyTexture){ 0 };
    }
    return texture_register(rhi, &t);
}

bool vk_texture_requirements(KlyRhi *rhi, const KlyTextureDesc *d, VkMemoryRequirements *out) {
    if (!texture_desc_valid(d)) return false;
    VkImageCreateInfo ici;
    texture_create_info(rhi, d, &ici);
    VkDeviceImageMemoryRequirements req = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
        .pCreateInfo = &ici,
    };
    VkMemoryRequirements2 mr = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
    vkGetDeviceImageMemoryRequirements(rhi->device, &req, &mr);
    *out = mr.memoryRequirements;
    return true;
}

VmaAllocation vk_memory_alloc(KlyRhi *rhi, const VkMemoryRequirements *req) {
    /* Raw allocations can't use VMA_MEMORY_USAGE_AUTO (no resource to inspect). */
    VmaAllocationCreateInfo aci = { .usage = VMA_MEMORY_USAGE_UNKNOWN, .preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT };
    VmaAllocation a = NULL;
    if (vmaAllocateMemory(rhi->vma, req, &aci, &a, NULL) != VK_SUCCESS) return NULL;
    return a;
}

void vk_memory_free_deferred(KlyRhi *rhi, VmaAllocation alloc) {
    if (!alloc) return;
    vk_defer(rhi, &(VkDeferred){ .kind = VK_DEFER_MEMORY, .u.memory = alloc });
}

void kly_rhi_texture_destroy(KlyRhi *rhi, KlyTexture tex) {
    if (!tex.id) return;
    kly_mutex_lock(&rhi->res_lock);
    VkTextureRes *r = rhi_pool_get(&rhi->textures, tex.id);
    VkDeferred d = { .kind = VK_DEFER_TEXTURE };
    bool ok = r != NULL;
    if (ok) {
        d.u.texture = *r;
        rhi_pool_release(&rhi->textures, tex.id);
    }
    kly_mutex_unlock(&rhi->res_lock);
    if (ok) vk_defer(rhi, &d);
    else kly_log_warn("rhi: destroying a stale texture handle %08x", tex.id);
}

const KlyTextureDesc *kly_rhi_texture_desc(KlyRhi *rhi, KlyTexture t) {
    VkTextureRes *r = vk_texture(rhi, t);
    return r ? &r->desc : NULL;
}

uint32_t kly_rhi_texture_bindless(KlyRhi *rhi, KlyTexture t) {
    VkTextureRes *r = vk_texture(rhi, t);
    return r ? r->bindless : KLY_BINDLESS_NONE;
}

uint32_t kly_rhi_texture_storage_bindless(KlyRhi *rhi, KlyTexture t, uint32_t mip) {
    VkTextureRes *r = vk_texture(rhi, t);
    return r && mip < VK_MAX_MIPS ? r->storage_bindless[mip] : KLY_BINDLESS_NONE;
}

/* ---- Samplers ------------------------------------------------------------------------- */

static VkSamplerAddressMode address_mode(KlyAddress a) {
    switch (a) {
    case KLY_ADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case KLY_ADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case KLY_ADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkCompareOp vk_compare_op(KlyCompare c);
VkCompareOp vk_compare_op(KlyCompare c) {
    switch (c) {
    case KLY_COMPARE_NEVER: return VK_COMPARE_OP_NEVER;
    case KLY_COMPARE_LESS: return VK_COMPARE_OP_LESS;
    case KLY_COMPARE_EQUAL: return VK_COMPARE_OP_EQUAL;
    case KLY_COMPARE_LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case KLY_COMPARE_GREATER: return VK_COMPARE_OP_GREATER;
    case KLY_COMPARE_NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case KLY_COMPARE_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

KlySampler kly_rhi_sampler_create(KlyRhi *rhi, const KlySamplerDesc *d) {
    KlySamplerDesc dd = d ? *d : (KlySamplerDesc){ 0 };
    VkSamplerReductionModeCreateInfo red = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
        .reductionMode = dd.reduction == KLY_REDUCTION_MIN   ? VK_SAMPLER_REDUCTION_MODE_MIN
                         : dd.reduction == KLY_REDUCTION_MAX ? VK_SAMPLER_REDUCTION_MODE_MAX
                                                             : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE,
    };
    VkSamplerCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = dd.reduction != KLY_REDUCTION_NONE ? &red : NULL,
        .magFilter = dd.mag_filter == KLY_FILTER_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR,
        .minFilter = dd.min_filter == KLY_FILTER_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR,
        .mipmapMode = dd.mip_filter == KLY_FILTER_NEAREST ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                                                          : VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = address_mode(dd.address_u),
        .addressModeV = address_mode(dd.address_v),
        .addressModeW = address_mode(dd.address_w),
        .anisotropyEnable = dd.max_anisotropy > 1.0f,
        .maxAnisotropy = KLY_MIN(dd.max_anisotropy, rhi->props.limits.maxSamplerAnisotropy),
        .compareEnable = dd.compare != KLY_COMPARE_NONE,
        .compareOp = vk_compare_op(dd.compare),
        .minLod = dd.min_lod,
        .maxLod = dd.max_lod > 0 ? dd.max_lod : VK_LOD_CLAMP_NONE,
        .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
    };
    VkSamplerRes s = { 0 };
    if (vkCreateSampler(rhi->device, &sci, NULL, &s.sampler) != VK_SUCCESS) return (KlySampler){ 0 };
    vk_set_name(rhi, VK_OBJECT_TYPE_SAMPLER, (uint64_t)s.sampler, dd.name);
    s.bindless = heap_alloc(rhi, VK_BIND_SAMPLERS);
    if (s.bindless != KLY_BINDLESS_NONE) {
        VkDescriptorImageInfo ii = { .sampler = s.sampler };
        heap_write(rhi, VK_BIND_SAMPLERS, s.bindless, &ii, NULL);
    }
    kly_mutex_lock(&rhi->res_lock);
    VkSamplerRes *res;
    uint32_t id = rhi_pool_alloc(&rhi->samplers, (void **)&res);
    *res = s;
    kly_mutex_unlock(&rhi->res_lock);
    return (KlySampler){ id };
}

void kly_rhi_sampler_destroy(KlyRhi *rhi, KlySampler s) {
    if (!s.id) return;
    kly_mutex_lock(&rhi->res_lock);
    VkSamplerRes *r = rhi_pool_get(&rhi->samplers, s.id);
    VkDeferred d = { .kind = VK_DEFER_SAMPLER };
    bool ok = r != NULL;
    if (ok) {
        d.u.sampler = *r;
        rhi_pool_release(&rhi->samplers, s.id);
    }
    kly_mutex_unlock(&rhi->res_lock);
    if (ok) vk_defer(rhi, &d);
}

uint32_t kly_rhi_sampler_bindless(KlyRhi *rhi, KlySampler s) {
    VkSamplerRes *r = rhi_pool_get(&rhi->samplers, s.id);
    return r ? r->bindless : KLY_BINDLESS_NONE;
}
