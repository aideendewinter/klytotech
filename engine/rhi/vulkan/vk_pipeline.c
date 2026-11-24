/* Vulkan backend: pipelines and the on-disk pipeline cache. */
#include "vk_internal.h"

#include "kly/fs.h"

#define CACHE_MAGIC 0x4350594bu /* "KYPC" */
#define CACHE_VERSION 1u

VkCompareOp vk_compare_op(KlyCompare c);

/* ---- Pipeline cache --------------------------------------------------------
 * File = our header (device identity) + the driver's blob. A blob from a
 * different device or driver is ignored rather than handed to the driver. */

bool vk_pipeline_cache_init(KlyRhi *rhi) {
    void *blob = NULL;
    size_t blob_size = 0;
    char *file = NULL;
    if (rhi->desc.pipeline_cache_path) {
        size_t size = 0;
        file = kly_fs_read(rhi->desc.pipeline_cache_path, &size);
        if (file && size >= sizeof(VkPipelineCacheHeader)) {
            VkPipelineCacheHeader h;
            memcpy(&h, file, sizeof h);
            bool match = h.magic == CACHE_MAGIC && h.version == CACHE_VERSION &&
                         h.vendor_id == rhi->props.vendorID && h.device_id == rhi->props.deviceID &&
                         h.driver_version == rhi->props.driverVersion &&
                         memcmp(h.uuid, rhi->props.pipelineCacheUUID, VK_UUID_SIZE) == 0 &&
                         h.data_size == size - sizeof h;
            if (match) {
                blob = file + sizeof h;
                blob_size = (size_t)h.data_size;
            } else {
                kly_log_info("rhi: pipeline cache %s is for another device or driver; ignoring",
                             rhi->desc.pipeline_cache_path);
            }
        }
    }
    VkPipelineCacheCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = blob_size,
        .pInitialData = blob,
    };
    VkResult r = vkCreatePipelineCache(rhi->device, &ci, NULL, &rhi->pipeline_cache);
    if (r != VK_SUCCESS && blob) {
        ci.initialDataSize = 0;
        ci.pInitialData = NULL;
        r = vkCreatePipelineCache(rhi->device, &ci, NULL, &rhi->pipeline_cache);
    }
    kly_free(file);
    return r == VK_SUCCESS;
}

bool kly_rhi_pipeline_cache_save(KlyRhi *rhi) {
    if (!rhi->desc.pipeline_cache_path || !rhi->pipeline_cache) return false;
    size_t size = 0;
    if (vkGetPipelineCacheData(rhi->device, rhi->pipeline_cache, &size, NULL) != VK_SUCCESS) return false;
    uint8_t *buf = kly_alloc(sizeof(VkPipelineCacheHeader) + size);
    VkPipelineCacheHeader h = {
        .magic = CACHE_MAGIC,
        .version = CACHE_VERSION,
        .vendor_id = rhi->props.vendorID,
        .device_id = rhi->props.deviceID,
        .driver_version = rhi->props.driverVersion,
        .data_size = 0,
    };
    memcpy(h.uuid, rhi->props.pipelineCacheUUID, VK_UUID_SIZE);
    bool ok = vkGetPipelineCacheData(rhi->device, rhi->pipeline_cache, &size, buf + sizeof h) == VK_SUCCESS;
    h.data_size = size;
    memcpy(buf, &h, sizeof h);
    if (ok) {
        KlyStr dir = kly_path_dirname(kly_str(rhi->desc.pipeline_cache_path));
        if (dir.len) {
            char *d = kly_strndup(dir.ptr, dir.len);
            kly_fs_mkdirs(d);
            kly_free(d);
        }
        ok = kly_fs_write(rhi->desc.pipeline_cache_path, buf, sizeof h + size);
    }
    kly_free(buf);
    return ok;
}

void vk_pipeline_cache_destroy(KlyRhi *rhi) {
    if (!rhi->pipeline_cache) return;
    kly_rhi_pipeline_cache_save(rhi);
    vkDestroyPipelineCache(rhi->device, rhi->pipeline_cache, NULL);
    rhi->pipeline_cache = VK_NULL_HANDLE;
}

/* ---- Pipelines ------------------------------------------------------------------ */

static VkShaderModule shader_module(KlyRhi *rhi, const KlyShaderDesc *s, const char *name) {
    if (!s->code || s->size == 0 || (s->size & 3)) {
        kly_log_error("rhi: pipeline '%s' has no valid SPIR-V", name ? name : "");
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = s->size,
        .pCode = s->code,
    };
    VkShaderModule m = VK_NULL_HANDLE;
    VK_CHECK(vkCreateShaderModule(rhi->device, &ci, NULL, &m));
    return m;
}

static KlyPipeline pipeline_register(KlyRhi *rhi, VkPipeline p, VkPipelineBindPoint bp, const char *name) {
    vk_set_name(rhi, VK_OBJECT_TYPE_PIPELINE, (uint64_t)p, name);
    kly_mutex_lock(&rhi->res_lock);
    VkPipelineRes *res;
    uint32_t id = rhi_pool_alloc(&rhi->pipelines, (void **)&res);
    res->pipeline = p;
    res->bind_point = bp;
    kly_mutex_unlock(&rhi->res_lock);
    return (KlyPipeline){ id };
}

KlyPipeline kly_rhi_compute_pipeline_create(KlyRhi *rhi, const KlyComputePipelineDesc *d) {
    VkShaderModule m = shader_module(rhi, &d->cs, d->name);
    if (!m) return (KlyPipeline){ 0 };
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = m,
            .pName = d->cs.entry ? d->cs.entry : "main",
        },
        .layout = rhi->layout,
    };
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vkCreateComputePipelines(rhi->device, rhi->pipeline_cache, 1, &ci, NULL, &p);
    vkDestroyShaderModule(rhi->device, m, NULL);
    if (r != VK_SUCCESS) {
        kly_log_error("rhi: compute pipeline '%s' failed (%d)", d->name ? d->name : "", (int)r);
        return (KlyPipeline){ 0 };
    }
    return pipeline_register(rhi, p, VK_PIPELINE_BIND_POINT_COMPUTE, d->name);
}

static VkPrimitiveTopology topology(KlyTopology t) {
    switch (t) {
    case KLY_TOPOLOGY_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case KLY_TOPOLOGY_LINE_LIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case KLY_TOPOLOGY_POINT_LIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkPipelineColorBlendAttachmentState blend_state(KlyBlend b) {
    VkPipelineColorBlendAttachmentState s = {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    if (b == KLY_BLEND_OPAQUE) return s;
    s.blendEnable = VK_TRUE;
    s.colorBlendOp = VK_BLEND_OP_ADD;
    s.alphaBlendOp = VK_BLEND_OP_ADD;
    s.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    s.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    switch (b) {
    case KLY_BLEND_ALPHA:
        s.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        s.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    case KLY_BLEND_PREMULTIPLIED:
        s.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        s.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    default: /* additive */
        s.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        s.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        s.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        break;
    }
    return s;
}

KlyPipeline kly_rhi_graphics_pipeline_create(KlyRhi *rhi, const KlyGraphicsPipelineDesc *d) {
    VkShaderModule vs = shader_module(rhi, &d->vs, d->name);
    VkShaderModule fs = d->fs.code ? shader_module(rhi, &d->fs, d->name) : VK_NULL_HANDLE;
    if (!vs || (d->fs.code && !fs)) {
        if (vs) vkDestroyShaderModule(rhi->device, vs, NULL);
        if (fs) vkDestroyShaderModule(rhi->device, fs, NULL);
        return (KlyPipeline){ 0 };
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vs, .pName = d->vs.entry ? d->vs.entry : "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = d->fs.entry ? d->fs.entry : "main" },
    };
    VkVertexInputBindingDescription vb[4];
    VkVertexInputAttributeDescription va[8];
    uint32_t nb = KLY_MIN(d->vertex.binding_count, 4u), na = KLY_MIN(d->vertex.attribute_count, 8u);
    for (uint32_t i = 0; i < nb; i++) {
        vb[i] = (VkVertexInputBindingDescription){ i, d->vertex.strides[i],
                                                   d->vertex.per_instance[i] ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                             : VK_VERTEX_INPUT_RATE_VERTEX };
    }
    for (uint32_t i = 0; i < na; i++) {
        const KlyVertexAttribute *a = &d->vertex.attributes[i];
        va[i] = (VkVertexInputAttributeDescription){ a->location, a->binding, vk_format(a->format), a->offset };
    }
    VkPipelineVertexInputStateCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = nb,
        .pVertexBindingDescriptions = vb,
        .vertexAttributeDescriptionCount = na,
        .pVertexAttributeDescriptions = va,
    };
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = topology(d->topology),
    };
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = d->wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL,
        .cullMode = d->cull == KLY_CULL_BACK ? VK_CULL_MODE_BACK_BIT
                    : d->cull == KLY_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT
                                                : VK_CULL_MODE_NONE,
        .frontFace = d->front_face == KLY_FRONT_CW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .depthBiasEnable = d->depth_bias != 0.0f || d->depth_bias_slope != 0.0f,
        .depthBiasConstantFactor = d->depth_bias,
        .depthBiasSlopeFactor = d->depth_bias_slope,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = d->depth_compare != KLY_COMPARE_NONE,
        .depthWriteEnable = d->depth_write,
        .depthCompareOp = vk_compare_op(d->depth_compare),
    };
    VkPipelineColorBlendAttachmentState blends[KLY_MAX_COLOR_TARGETS];
    VkFormat color_formats[KLY_MAX_COLOR_TARGETS];
    uint32_t nc = KLY_MIN(d->color_count, KLY_MAX_COLOR_TARGETS);
    for (uint32_t i = 0; i < nc; i++) {
        blends[i] = blend_state(d->blend[i]);
        color_formats[i] = vk_format(d->color_formats[i]);
    }
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = nc,
        .pAttachments = blends,
    };
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = KLY_ARRAY_COUNT(dyn),
        .pDynamicStates = dyn,
    };
    KlyFormatInfo dfi = kly_format_info(d->depth_format);
    VkPipelineRenderingCreateInfo rci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = nc,
        .pColorAttachmentFormats = color_formats,
        .depthAttachmentFormat = dfi.depth ? vk_format(d->depth_format) : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat = dfi.stencil ? vk_format(d->depth_format) : VK_FORMAT_UNDEFINED,
    };
    VkGraphicsPipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rci,
        .stageCount = fs ? 2u : 1u,
        .pStages = stages,
        .pVertexInputState = &vi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vp,
        .pRasterizationState = &rs,
        .pMultisampleState = &ms,
        .pDepthStencilState = &ds,
        .pColorBlendState = &cb,
        .pDynamicState = &dy,
        .layout = rhi->layout,
    };
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(rhi->device, rhi->pipeline_cache, 1, &ci, NULL, &p);
    vkDestroyShaderModule(rhi->device, vs, NULL);
    if (fs) vkDestroyShaderModule(rhi->device, fs, NULL);
    if (r != VK_SUCCESS) {
        kly_log_error("rhi: graphics pipeline '%s' failed (%d)", d->name ? d->name : "", (int)r);
        return (KlyPipeline){ 0 };
    }
    return pipeline_register(rhi, p, VK_PIPELINE_BIND_POINT_GRAPHICS, d->name);
}

void kly_rhi_pipeline_destroy(KlyRhi *rhi, KlyPipeline p) {
    if (!p.id) return;
    kly_mutex_lock(&rhi->res_lock);
    VkPipelineRes *r = rhi_pool_get(&rhi->pipelines, p.id);
    VkDeferred d = { .kind = VK_DEFER_PIPELINE };
    bool ok = r != NULL;
    if (ok) {
        d.u.pipeline = *r;
        rhi_pool_release(&rhi->pipelines, p.id);
    }
    kly_mutex_unlock(&rhi->res_lock);
    if (ok) vk_defer(rhi, &d);
}
