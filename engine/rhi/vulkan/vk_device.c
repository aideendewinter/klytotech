/* Vulkan backend: instance, device, queues, bindless heap, frames and submission. */
#include "vk_internal.h"

#include <stdio.h>
#include <stdlib.h>

void vk_check_result(VkResult r, const char *what, const char *file, int line) {
    if (r != VK_SUCCESS) kly_log_impl(KLY_LOG_ERROR, file, line, "vulkan: %s failed (%d)", what, (int)r);
}

void vk_set_name(KlyRhi *rhi, VkObjectType type, uint64_t handle, const char *name) {
    if (!rhi->debug_utils || !name || !handle) return;
    VkDebugUtilsObjectNameInfoEXT ni = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .objectType = type,
        .objectHandle = handle,
        .pObjectName = name,
    };
    vkSetDebugUtilsObjectNameEXT(rhi->device, &ni);
}

uint32_t vk_phys_queue(const KlyRhi *rhi, KlyQueue q) {
    return rhi->queue_map[(unsigned)q < KLY_QUEUE_COUNT ? q : KLY_QUEUE_GRAPHICS];
}

uint64_t vk_queue_completed(KlyRhi *rhi, uint32_t phys) {
    uint64_t v = 0;
    VK_CHECK(vkGetSemaphoreCounterValue(rhi->device, rhi->queues[phys].timeline, &v));
    return v;
}

void vk_queue_wait(KlyRhi *rhi, uint32_t phys, uint64_t value) {
    if (value == 0) return;
    VkSemaphoreWaitInfo wi = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &rhi->queues[phys].timeline,
        .pValues = &value,
    };
    VK_CHECK(vkWaitSemaphores(rhi->device, &wi, UINT64_MAX));
}

uint64_t vk_current_frame(const KlyRhi *rhi) { return rhi->frame_index; }

/* ---- Validation ---------------------------------------------------------- */

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
                                                     VkDebugUtilsMessageTypeFlagsEXT type,
                                                     const VkDebugUtilsMessengerCallbackDataEXT *data,
                                                     void *user) {
    KlyRhi *rhi = user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        atomic_fetch_add(&rhi->validation_errors, 1);
        kly_log_error("vulkan validation: %s", data->pMessage);
    } else if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        kly_log_warn("vulkan validation: %s", data->pMessage);
    }
    return VK_FALSE;
}

static bool has_layer(const char *name) {
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, NULL);
    VkLayerProperties *props = KLY_NEW_ARRAY(VkLayerProperties, n ? n : 1);
    vkEnumerateInstanceLayerProperties(&n, props);
    bool found = false;
    for (uint32_t i = 0; i < n && !found; i++) found = strcmp(props[i].layerName, name) == 0;
    kly_free(props);
    return found;
}

static bool has_instance_ext(const VkExtensionProperties *exts, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) {
        if (strcmp(exts[i].extensionName, name) == 0) return true;
    }
    return false;
}

static bool create_instance(KlyRhi *rhi) {
    const KlyRhiDesc *d = &rhi->desc;
    bool want_validation = d->validation == KLY_RHI_VALIDATION_ON;
#ifndef NDEBUG
    want_validation |= d->validation == KLY_RHI_VALIDATION_AUTO;
#endif
    if (getenv("KLY_RHI_VALIDATION")) want_validation = atoi(getenv("KLY_RHI_VALIDATION")) != 0;
    const char *layer = "VK_LAYER_KHRONOS_validation";
    bool validation = want_validation && has_layer(layer);
    if (want_validation && !validation && d->validation == KLY_RHI_VALIDATION_ON)
        kly_log_warn("rhi: %s requested but not installed", layer);

    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties *exts = KLY_NEW_ARRAY(VkExtensionProperties, n ? n : 1);
    vkEnumerateInstanceExtensionProperties(NULL, &n, exts);
    const char *enabled[8];
    uint32_t count = 0;
    rhi->debug_utils = has_instance_ext(exts, n, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (rhi->debug_utils) enabled[count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    bool portability = has_instance_ext(exts, n, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    if (portability) enabled[count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    if (d->window_system != KLY_WINDOW_NONE) {
        const char *plat = vk_surface_extension(d->window_system);
        if (!has_instance_ext(exts, n, VK_KHR_SURFACE_EXTENSION_NAME) || !plat ||
            !has_instance_ext(exts, n, plat)) {
            kly_log_error("rhi: surface extensions for window system %d are not available",
                          (int)d->window_system);
            kly_free(exts);
            return false;
        }
        enabled[count++] = VK_KHR_SURFACE_EXTENSION_NAME;
        enabled[count++] = plat;
    }
    kly_free(exts);

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = d->app_name ? d->app_name : "klytotech",
        .pEngineName = "Klytotech",
        .apiVersion = VK_API_VERSION_1_3,
    };
    VkDebugUtilsMessengerCreateInfoEXT dbg = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = debug_callback,
        .pUserData = rhi,
    };
    /* Synchronization validation catches missing barriers, which the render
     * graph is supposed to make impossible. */
    VkValidationFeatureEnableEXT enables[] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT };
    VkValidationFeaturesEXT vf = {
        .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
        .pNext = rhi->debug_utils ? &dbg : NULL,
        .enabledValidationFeatureCount = KLY_ARRAY_COUNT(enables),
        .pEnabledValidationFeatures = enables,
    };
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = validation ? (const void *)&vf : (rhi->debug_utils ? (const void *)&dbg : NULL),
        .flags = portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0,
        .pApplicationInfo = &app,
        .enabledLayerCount = validation ? 1u : 0u,
        .ppEnabledLayerNames = &layer,
        .enabledExtensionCount = count,
        .ppEnabledExtensionNames = enabled,
    };
    VkResult r = vkCreateInstance(&ci, NULL, &rhi->instance);
    if (r != VK_SUCCESS) {
        kly_log_error("rhi: vkCreateInstance failed (%d)", (int)r);
        return false;
    }
    volkLoadInstanceOnly(rhi->instance);
    if (rhi->debug_utils) vkCreateDebugUtilsMessengerEXT(rhi->instance, &dbg, NULL, &rhi->messenger);
    rhi->info.validation = validation;
    return true;
}

/* ---- Physical device --------------------------------------------------------- */

typedef struct DeviceFeatures {
    VkPhysicalDeviceFeatures2 f;
    VkPhysicalDeviceVulkan11Features v11;
    VkPhysicalDeviceVulkan12Features v12;
    VkPhysicalDeviceVulkan13Features v13;
} DeviceFeatures;

static void features_chain(DeviceFeatures *df) {
    memset(df, 0, sizeof *df);
    df->f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    df->v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    df->v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    df->v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    df->f.pNext = &df->v11;
    df->v11.pNext = &df->v12;
    df->v12.pNext = &df->v13;
}

static bool device_suitable(VkPhysicalDevice pd, const VkPhysicalDeviceProperties *p, bool want_swapchain) {
    if (p->apiVersion < VK_API_VERSION_1_3) return false;
    DeviceFeatures df;
    features_chain(&df);
    vkGetPhysicalDeviceFeatures2(pd, &df.f);
    const VkPhysicalDeviceVulkan12Features *v12 = &df.v12;
    const VkPhysicalDeviceVulkan13Features *v13 = &df.v13;
    bool ok = v13->dynamicRendering && v13->synchronization2 && v12->timelineSemaphore &&
              v12->descriptorIndexing && v12->runtimeDescriptorArray &&
              v12->descriptorBindingPartiallyBound &&
              v12->descriptorBindingSampledImageUpdateAfterBind &&
              v12->descriptorBindingStorageBufferUpdateAfterBind &&
              v12->descriptorBindingStorageImageUpdateAfterBind &&
              v12->descriptorBindingUpdateUnusedWhilePending &&
              v12->shaderSampledImageArrayNonUniformIndexing &&
              v12->shaderStorageBufferArrayNonUniformIndexing && v12->drawIndirectCount &&
              v12->hostQueryReset && df.f.features.multiDrawIndirect &&
              df.f.features.drawIndirectFirstInstance && df.f.features.shaderClipDistance &&
              /* the bindless heap's buffers are read-write in every stage */
              df.f.features.vertexPipelineStoresAndAtomics && df.f.features.fragmentStoresAndAtomics;
    if (!ok) return false;
    if (want_swapchain) {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
        VkExtensionProperties *e = KLY_NEW_ARRAY(VkExtensionProperties, n ? n : 1);
        vkEnumerateDeviceExtensionProperties(pd, NULL, &n, e);
        ok = has_instance_ext(e, n, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        kly_free(e);
    }
    return ok;
}

static int device_score(const VkPhysicalDeviceProperties *p, const char *hint) {
    int s = 0;
    switch (p->deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: s = 400; break;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: s = 300; break;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: s = 200; break;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: s = 100; break;
    default: s = 50; break;
    }
    if (hint && *hint && strstr(p->deviceName, hint)) s += 1000;
    return s;
}

static bool pick_device(KlyRhi *rhi) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(rhi->instance, &n, NULL);
    if (n == 0) {
        kly_log_warn("rhi: no Vulkan devices");
        return false;
    }
    VkPhysicalDevice *pds = KLY_NEW_ARRAY(VkPhysicalDevice, n);
    vkEnumeratePhysicalDevices(rhi->instance, &n, pds);
    int best = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        if (!device_suitable(pds[i], &p, rhi->desc.window_system != KLY_WINDOW_NONE)) {
            kly_log_info("rhi: skipping %s (missing Vulkan 1.3 features)", p.deviceName);
            continue;
        }
        int s = device_score(&p, rhi->desc.device_name_hint);
        if (s > best) {
            best = s;
            rhi->phys = pds[i];
            rhi->props = p;
        }
    }
    kly_free(pds);
    if (best < 0) {
        kly_log_warn("rhi: no device supports the Vulkan 1.3 baseline");
        return false;
    }
    return true;
}

/* ---- Logical device and queues ------------------------------------------ */

static bool create_device(KlyRhi *rhi) {
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(rhi->phys, &nf, NULL);
    VkQueueFamilyProperties *fam = KLY_NEW_ARRAY(VkQueueFamilyProperties, nf);
    vkGetPhysicalDeviceQueueFamilyProperties(rhi->phys, &nf, fam);
    uint32_t gfx = UINT32_MAX, comp = UINT32_MAX, xfer = UINT32_MAX;
    for (uint32_t i = 0; i < nf; i++) {
        VkQueueFlags f = fam[i].queueFlags;
        if (gfx == UINT32_MAX && (f & VK_QUEUE_GRAPHICS_BIT) && (f & VK_QUEUE_COMPUTE_BIT)) gfx = i;
        if (comp == UINT32_MAX && (f & VK_QUEUE_COMPUTE_BIT) && !(f & VK_QUEUE_GRAPHICS_BIT)) comp = i;
        if (xfer == UINT32_MAX && (f & VK_QUEUE_TRANSFER_BIT) &&
            !(f & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
            xfer = i;
    }
    if (gfx == UINT32_MAX) {
        kly_free(fam);
        kly_log_error("rhi: no graphics+compute queue family");
        return false;
    }
    if (rhi->desc.disable_async_compute) comp = UINT32_MAX;
    if (rhi->desc.disable_transfer_queue) xfer = UINT32_MAX;

    uint32_t fams[VK_MAX_PHYS_QUEUES] = { gfx, comp, xfer };
    rhi->queue_count = 0;
    VkDeviceQueueCreateInfo qci[VK_MAX_PHYS_QUEUES];
    float prio = 1.0f;
    for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++) {
        if (fams[q] == UINT32_MAX) {
            rhi->queue_map[q] = 0;
            continue;
        }
        uint32_t idx = rhi->queue_count++;
        rhi->queue_map[q] = idx;
        rhi->queues[idx].family = fams[q];
        rhi->queues[idx].timestamps = fam[fams[q]].timestampValidBits != 0;
        qci[idx] = (VkDeviceQueueCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = fams[q],
            .queueCount = 1,
            .pQueuePriorities = &prio,
        };
        rhi->families[rhi->family_count++] = fams[q];
    }
    kly_free(fam);
    rhi->info.async_compute = comp != UINT32_MAX;
    rhi->info.transfer_queue = xfer != UINT32_MAX;

    DeviceFeatures sup;
    features_chain(&sup);
    vkGetPhysicalDeviceFeatures2(rhi->phys, &sup.f);

    DeviceFeatures en;
    features_chain(&en);
    en.f.features.multiDrawIndirect = VK_TRUE;
    en.f.features.drawIndirectFirstInstance = VK_TRUE;
    en.f.features.shaderClipDistance = VK_TRUE; /* placed zones' clip planes (portal ghosts) */
    /* g_buffers (shaders/bindless.slang) is a RWByteAddressBuffer array seen
     * by every stage, so vertex and fragment shaders carry writable storage
     * buffers even when they only read. */
    en.f.features.vertexPipelineStoresAndAtomics = VK_TRUE;
    en.f.features.fragmentStoresAndAtomics = VK_TRUE;
    en.f.features.samplerAnisotropy = sup.f.features.samplerAnisotropy;
    en.f.features.fillModeNonSolid = sup.f.features.fillModeNonSolid;
    en.f.features.textureCompressionBC = sup.f.features.textureCompressionBC;
    rhi->bc_enabled = sup.f.features.textureCompressionBC;
    en.f.features.shaderInt16 = sup.f.features.shaderInt16;
    en.f.features.shaderInt64 = sup.f.features.shaderInt64;
    en.f.features.depthClamp = sup.f.features.depthClamp;
    en.f.features.shaderStorageImageWriteWithoutFormat = sup.f.features.shaderStorageImageWriteWithoutFormat;
    en.f.features.shaderStorageImageReadWithoutFormat = sup.f.features.shaderStorageImageReadWithoutFormat;
    en.v11.shaderDrawParameters = sup.v11.shaderDrawParameters;
    en.v11.storageBuffer16BitAccess = sup.v11.storageBuffer16BitAccess;
    en.v12.timelineSemaphore = VK_TRUE;
    en.v12.descriptorIndexing = VK_TRUE;
    en.v12.runtimeDescriptorArray = VK_TRUE;
    en.v12.descriptorBindingPartiallyBound = VK_TRUE;
    en.v12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    en.v12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    en.v12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
    en.v12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
    en.v12.descriptorBindingVariableDescriptorCount = sup.v12.descriptorBindingVariableDescriptorCount;
    en.v12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    en.v12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    en.v12.shaderStorageImageArrayNonUniformIndexing = sup.v12.shaderStorageImageArrayNonUniformIndexing;
    en.v12.drawIndirectCount = VK_TRUE;
    en.v12.hostQueryReset = VK_TRUE;
    en.v12.samplerFilterMinmax = sup.v12.samplerFilterMinmax;
    en.v12.scalarBlockLayout = sup.v12.scalarBlockLayout;
    en.v12.bufferDeviceAddress = sup.v12.bufferDeviceAddress;
    en.v12.shaderFloat16 = sup.v12.shaderFloat16;
    en.v12.storageBuffer8BitAccess = sup.v12.storageBuffer8BitAccess;
    en.v12.vulkanMemoryModel = sup.v12.vulkanMemoryModel;
    en.v12.vulkanMemoryModelDeviceScope = sup.v12.vulkanMemoryModelDeviceScope;
    en.v13.dynamicRendering = VK_TRUE;
    en.v13.synchronization2 = VK_TRUE;
    en.v13.maintenance4 = sup.v13.maintenance4;
    en.v13.shaderDemoteToHelperInvocation = sup.v13.shaderDemoteToHelperInvocation;

    const char *exts[3];
    uint32_t next = 0;
    if (rhi->desc.window_system != KLY_WINDOW_NONE) exts[next++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    /* External memory (sharing textures with another process; rhi.h). */
#if defined(_WIN32)
    const char *ext_mem = "VK_KHR_external_memory_win32";
#else
    const char *ext_mem = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
#endif
    {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties(rhi->phys, NULL, &n, NULL);
        VkExtensionProperties *e = KLY_NEW_ARRAY(VkExtensionProperties, n ? n : 1);
        vkEnumerateDeviceExtensionProperties(rhi->phys, NULL, &n, e);
        rhi->external_memory = has_instance_ext(e, n, ext_mem);
        kly_free(e);
        if (rhi->external_memory) exts[next++] = ext_mem;
    }

    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &en.f,
        .queueCreateInfoCount = rhi->queue_count,
        .pQueueCreateInfos = qci,
        .enabledExtensionCount = next,
        .ppEnabledExtensionNames = exts,
    };
    VkResult r = vkCreateDevice(rhi->phys, &dci, NULL, &rhi->device);
    if (r != VK_SUCCESS) {
        kly_log_error("rhi: vkCreateDevice failed (%d)", (int)r);
        return false;
    }
    volkLoadDevice(rhi->device);

    for (uint32_t i = 0; i < rhi->queue_count; i++) {
        VkPhysQueue *q = &rhi->queues[i];
        vkGetDeviceQueue(rhi->device, q->family, 0, &q->queue);
        kly_mutex_init(&q->lock);
        VkSemaphoreTypeCreateInfo tci = {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        };
        VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &tci };
        VK_CHECK(vkCreateSemaphore(rhi->device, &sci, NULL, &q->timeline));
        static const char *names[] = { "graphics timeline", "compute timeline", "transfer timeline" };
        vk_set_name(rhi, VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)q->timeline, names[i]);
    }
    return true;
}

static bool create_allocator(KlyRhi *rhi) {
    VmaVulkanFunctions fns = {
        .vkGetInstanceProcAddr = vkGetInstanceProcAddr,
        .vkGetDeviceProcAddr = vkGetDeviceProcAddr,
    };
    VmaAllocatorCreateInfo ci = {
        .physicalDevice = rhi->phys,
        .device = rhi->device,
        .instance = rhi->instance,
        .pVulkanFunctions = &fns,
        .vulkanApiVersion = VK_API_VERSION_1_3,
    };
    return vmaCreateAllocator(&ci, &rhi->vma) == VK_SUCCESS;
}

/* ---- Bindless heap -------------------------------------------------------------- */

static bool create_heap(KlyRhi *rhi) {
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    vkGetPhysicalDeviceProperties2(rhi->phys, &p2);
    uint32_t n_tex = KLY_MIN(65536u, p12.maxDescriptorSetUpdateAfterBindSampledImages);
    uint32_t n_smp = KLY_MIN(1024u, p12.maxDescriptorSetUpdateAfterBindSamplers);
    uint32_t n_buf = KLY_MIN(65536u, p12.maxDescriptorSetUpdateAfterBindStorageBuffers);
    uint32_t n_img = KLY_MIN(16384u, p12.maxDescriptorSetUpdateAfterBindStorageImages);
    uint32_t stage_cap = p12.maxPerStageUpdateAfterBindResources;
    /* Keep the per-stage total inside the device limit. */
    while ((uint64_t)n_tex + n_smp + n_buf + n_img > stage_cap && n_tex > 1024) {
        n_tex /= 2;
        n_buf /= 2;
        n_img = KLY_MAX(n_img / 2, 256u);
    }
    rhi->info.max_bindless_textures = n_tex;
    rhi->info.max_bindless_samplers = n_smp;
    rhi->info.max_bindless_buffers = n_buf;
    rhi->info.max_bindless_storage_images = n_img;
    uint32_t counts[VK_BIND_COUNT] = { n_tex, n_smp, n_buf, n_img };
    VkDescriptorType types[VK_BIND_COUNT] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
    };
    VkDescriptorSetLayoutBinding binds[VK_BIND_COUNT];
    VkDescriptorBindingFlags flags[VK_BIND_COUNT];
    VkDescriptorPoolSize sizes[VK_BIND_COUNT];
    for (uint32_t i = 0; i < VK_BIND_COUNT; i++) {
        binds[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = types[i],
            .descriptorCount = counts[i],
            .stageFlags = VK_SHADER_STAGE_ALL,
        };
        flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                   VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
        sizes[i] = (VkDescriptorPoolSize){ types[i], counts[i] };
        rhi_slots_init(&rhi->slots[i], counts[i]);
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = VK_BIND_COUNT,
        .pBindingFlags = flags,
    };
    VkDescriptorSetLayoutCreateInfo lci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = &bf,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount = VK_BIND_COUNT,
        .pBindings = binds,
    };
    if (vkCreateDescriptorSetLayout(rhi->device, &lci, NULL, &rhi->set_layout) != VK_SUCCESS) return false;
    VkDescriptorPoolCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
        .maxSets = 1,
        .poolSizeCount = VK_BIND_COUNT,
        .pPoolSizes = sizes,
    };
    if (vkCreateDescriptorPool(rhi->device, &pci, NULL, &rhi->desc_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = rhi->desc_pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &rhi->set_layout,
    };
    if (vkAllocateDescriptorSets(rhi->device, &ai, &rhi->heap) != VK_SUCCESS) return false;
    vk_set_name(rhi, VK_OBJECT_TYPE_DESCRIPTOR_SET, (uint64_t)rhi->heap, "bindless heap");

    VkPushConstantRange pcr = { VK_SHADER_STAGE_ALL, 0, KLY_PUSH_CONSTANT_SIZE };
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &rhi->set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pcr,
    };
    return vkCreatePipelineLayout(rhi->device, &plci, NULL, &rhi->layout) == VK_SUCCESS;
}

/* ---- Frames ---------------------------------------------------------------------- */

static bool create_frames(KlyRhi *rhi) {
    for (uint32_t i = 0; i < rhi->info.frames_in_flight; i++) {
        VkFrame *f = &rhi->frames[i];
        kly_mutex_init(&f->scope_lock);
        if (rhi->info.timestamps) {
            VkQueryPoolCreateInfo qci = {
                .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                .queryType = VK_QUERY_TYPE_TIMESTAMP,
                .queryCount = VK_QUERIES_PER_FRAME,
            };
            if (vkCreateQueryPool(rhi->device, &qci, NULL, &f->queries) != VK_SUCCESS) return false;
            vkResetQueryPool(rhi->device, f->queries, 0, VK_QUERIES_PER_FRAME);
        }
    }
    uint64_t seg = rhi->desc.staging_ring_size ? rhi->desc.staging_ring_size : (16ull << 20);
    rhi->staging_segment = KLY_ALIGN_UP(seg, 256ull);
    rhi->staging = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){
        .size = rhi->staging_segment * rhi->info.frames_in_flight,
        .usage = KLY_BUFFER_TRANSFER_SRC,
        .memory = KLY_MEMORY_UPLOAD,
        .name = "staging ring",
    });
    rhi->staging_ptr = kly_rhi_buffer_map(rhi, rhi->staging);
    return rhi->staging_ptr != NULL;
}

/* ---- Create / destroy ------------------------------------------------------------- */

KlyRhi *kly_rhi_create(const KlyRhiDesc *desc) {
    static KlyMutex volk_lock = KLY_MUTEX_INIT;
    static int volk_state; /* 0 untried, 1 ok, -1 failed */
    kly_mutex_lock(&volk_lock);
    if (volk_state == 0) volk_state = volkInitialize() == VK_SUCCESS ? 1 : -1;
    kly_mutex_unlock(&volk_lock);
    if (volk_state < 0) {
        kly_log_warn("rhi: Vulkan loader not found");
        return NULL;
    }
    KlyRhi *rhi = KLY_NEW(KlyRhi);
    rhi->desc = desc ? *desc : (KlyRhiDesc){ 0 };
    rhi->info.frames_in_flight = rhi->desc.frames_in_flight ? rhi->desc.frames_in_flight : 2;
    rhi->info.frames_in_flight = KLY_CLAMP(rhi->info.frames_in_flight, 1u, KLY_MAX_FRAMES_IN_FLIGHT);
    kly_mutex_init(&rhi->res_lock);
    kly_mutex_init(&rhi->cmd_lock);
    kly_mutex_init(&rhi->heap_lock);
    rhi_pool_init(&rhi->buffers, sizeof(VkBufferRes));
    rhi_pool_init(&rhi->textures, sizeof(VkTextureRes));
    rhi_pool_init(&rhi->samplers, sizeof(VkSamplerRes));
    rhi_pool_init(&rhi->pipelines, sizeof(VkPipelineRes));
    rhi->desc.pipeline_cache_path = desc && desc->pipeline_cache_path ? kly_strdup(desc->pipeline_cache_path) : NULL;
    rhi->desc.app_name = NULL;
    rhi->desc.device_name_hint = NULL;

    if (!create_instance(rhi)) goto fail;
    rhi->desc.device_name_hint = desc ? desc->device_name_hint : NULL;
    if (!pick_device(rhi)) goto fail;
    rhi->desc.device_name_hint = NULL;
    snprintf(rhi->info.device_name, sizeof rhi->info.device_name, "%s", rhi->props.deviceName);
    rhi->info.vendor_id = rhi->props.vendorID;
    rhi->info.device_id = rhi->props.deviceID;
    rhi->info.software = rhi->props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    rhi->info.timestamp_period_ns = rhi->props.limits.timestampPeriod;
    if (!create_device(rhi)) goto fail;
    {
        VkPhysicalDeviceIDProperties id = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id };
        vkGetPhysicalDeviceProperties2(rhi->phys, &p2);
        memcpy(rhi->info.device_uuid, id.deviceUUID, sizeof rhi->info.device_uuid);
        memcpy(rhi->info.driver_uuid, id.driverUUID, sizeof rhi->info.driver_uuid);
        rhi->info.external_memory = rhi->external_memory;
    }
    rhi->info.timestamps = rhi->props.limits.timestampComputeAndGraphics && rhi->queues[0].timestamps;
    if (!create_allocator(rhi)) goto fail;
    if (!create_heap(rhi)) goto fail;
    if (!vk_pipeline_cache_init(rhi)) goto fail;
    if (!create_frames(rhi)) goto fail;
    kly_log_info("rhi: %s (validation %s)", rhi->info.device_name, rhi->info.validation ? "on" : "off");
    return rhi;
fail:
    kly_rhi_destroy(rhi);
    return NULL;
}

void kly_rhi_destroy(KlyRhi *rhi) {
    if (!rhi) return;
    if (rhi->device) {
        vkDeviceWaitIdle(rhi->device);
        if (rhi->staging.id) kly_rhi_buffer_destroy(rhi, rhi->staging);
        rhi->staging.id = 0;
        vk_cmd_lists_destroy(rhi);
        vk_release_deferred(rhi, UINT64_MAX);
        vk_destroy_all_resources(rhi);
        vk_pipeline_cache_destroy(rhi);
        for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
            if (rhi->frames[i].queries) vkDestroyQueryPool(rhi->device, rhi->frames[i].queries, NULL);
            kly_vec_free(&rhi->frames[i].scopes);
        }
        if (rhi->layout) vkDestroyPipelineLayout(rhi->device, rhi->layout, NULL);
        if (rhi->desc_pool) vkDestroyDescriptorPool(rhi->device, rhi->desc_pool, NULL);
        if (rhi->set_layout) vkDestroyDescriptorSetLayout(rhi->device, rhi->set_layout, NULL);
        if (rhi->vma) vmaDestroyAllocator(rhi->vma);
        for (uint32_t i = 0; i < rhi->queue_count; i++) {
            if (rhi->queues[i].timeline) vkDestroySemaphore(rhi->device, rhi->queues[i].timeline, NULL);
        }
        vkDestroyDevice(rhi->device, NULL);
    }
    if (rhi->messenger) vkDestroyDebugUtilsMessengerEXT(rhi->instance, rhi->messenger, NULL);
    if (rhi->instance) vkDestroyInstance(rhi->instance, NULL);
    for (uint32_t i = 0; i < VK_BIND_COUNT; i++) rhi_slots_free_all(&rhi->slots[i]);
    rhi_pool_free_all(&rhi->buffers);
    rhi_pool_free_all(&rhi->textures);
    rhi_pool_free_all(&rhi->samplers);
    rhi_pool_free_all(&rhi->pipelines);
    kly_vec_free(&rhi->deferred);
    kly_vec_free(&rhi->scope_results);
    kly_free((void *)rhi->desc.pipeline_cache_path);
    kly_free(rhi);
}

const KlyRhiInfo *kly_rhi_info(const KlyRhi *rhi) { return &rhi->info; }

uint32_t kly_rhi_validation_errors(const KlyRhi *rhi) {
    return atomic_load(&((KlyRhi *)rhi)->validation_errors);
}

void kly_rhi_live_counts(const KlyRhi *rhi, uint32_t out[4]) {
    out[0] = rhi->buffers.live - (rhi->staging.id ? 1u : 0u);
    out[1] = rhi->textures.live;
    out[2] = rhi->samplers.live;
    out[3] = rhi->pipelines.live;
}

uint32_t kly_rhi_pending_destructions(const KlyRhi *rhi) {
    KlyRhi *r = (KlyRhi *)rhi;
    kly_mutex_lock(&r->res_lock);
    uint32_t n = r->deferred.len;
    kly_mutex_unlock(&r->res_lock);
    return n;
}

/* ---- Frames ------------------------------------------------------------------------ */

uint64_t kly_rhi_frame_index(const KlyRhi *rhi) { return rhi->frame_index; }
uint32_t kly_rhi_frame_slot(const KlyRhi *rhi) {
    return (uint32_t)(rhi->frame_index % rhi->info.frames_in_flight);
}

void kly_rhi_frame_begin(KlyRhi *rhi) {
    VkFrame *f = &rhi->frames[kly_rhi_frame_slot(rhi)];
    /* The slot was last used frames_in_flight frames ago: wait for it. */
    for (uint32_t q = 0; q < rhi->queue_count; q++) vk_queue_wait(rhi, q, f->values[q]);
    if (rhi->frame_index >= rhi->info.frames_in_flight)
        rhi->completed_frame = rhi->frame_index - rhi->info.frames_in_flight + 1;
    vk_frame_resolve_scopes(rhi, f);
    vk_release_deferred(rhi, rhi->completed_frame);
    f->frame_index = rhi->frame_index;
    atomic_store(&rhi->staging_used, 0);
}

void kly_rhi_frame_end(KlyRhi *rhi) {
    VkFrame *f = &rhi->frames[kly_rhi_frame_slot(rhi)];
    for (uint32_t q = 0; q < rhi->queue_count; q++) f->values[q] = rhi->queues[q].next_value;
    rhi->frame_index++;
}

/* ---- Submission ------------------------------------------------------------------------ */

KlySyncPoint kly_rhi_submit(KlyRhi *rhi, const KlySubmitDesc *d);

bool kly_rhi_sync_done(KlyRhi *rhi, KlySyncPoint p) {
    if (p.value == 0) return true;
    return vk_queue_completed(rhi, vk_phys_queue(rhi, (KlyQueue)p.queue)) >= p.value;
}

void kly_rhi_sync_wait(KlyRhi *rhi, KlySyncPoint p) {
    vk_queue_wait(rhi, vk_phys_queue(rhi, (KlyQueue)p.queue), p.value);
}

void kly_rhi_wait_idle(KlyRhi *rhi) {
    for (uint32_t q = 0; q < rhi->queue_count; q++) vk_queue_wait(rhi, q, rhi->queues[q].next_value);
    /* Resolve timestamps in frame order so the newest frame wins. */
    for (uint64_t i = 0; i < rhi->info.frames_in_flight; i++) {
        uint64_t frame = rhi->frame_index + 1 + i; /* oldest slot first, current slot last */
        vk_frame_resolve_scopes(rhi, &rhi->frames[frame % rhi->info.frames_in_flight]);
    }
    rhi->completed_frame = rhi->frame_index + 1;
    vk_release_deferred(rhi, UINT64_MAX);
}
