/* Vulkan backend: surfaces and swapchains.
 *
 * Surfaces are created from native window handles (KlyNativeWindow) so the
 * RHI needs no windowing library. The platform create-info structs are
 * mirrored here instead of including vulkan_xlib.h & co, which would pull in
 * X11/Wayland/Windows headers; their layouts are fixed by the Vulkan ABI.
 *
 * Not exercised by the headless tests. */
#include "vk_internal.h"

const char *vk_surface_extension(KlyWindowSystem ws) {
    switch (ws) {
    case KLY_WINDOW_WIN32: return "VK_KHR_win32_surface";
    case KLY_WINDOW_XLIB: return "VK_KHR_xlib_surface";
    case KLY_WINDOW_XCB: return "VK_KHR_xcb_surface";
    case KLY_WINDOW_WAYLAND: return "VK_KHR_wayland_surface";
    case KLY_WINDOW_METAL: return "VK_EXT_metal_surface";
    default: return NULL;
    }
}

typedef struct SurfaceInfoPtrPair { /* Win32, Wayland, Metal-ish: two pointers */
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    void *a;
    void *b;
} SurfaceInfoPtrPair;

typedef struct SurfaceInfoXlib {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    void *dpy;
    unsigned long window;
} SurfaceInfoXlib;

typedef struct SurfaceInfoXcb {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    void *connection;
    uint32_t window;
} SurfaceInfoXcb;

typedef struct SurfaceInfoMetal {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    const void *layer;
} SurfaceInfoMetal;

typedef VkResult(VKAPI_PTR *CreateSurfaceFn)(VkInstance, const void *, const VkAllocationCallbacks *, VkSurfaceKHR *);

static VkSurfaceKHR create_surface(KlyRhi *rhi, const KlyNativeWindow *w) {
    const char *fn_name = NULL;
    const void *info = NULL;
    SurfaceInfoPtrPair pp = { 0 };
    SurfaceInfoXlib xl = { 0 };
    SurfaceInfoXcb xc = { 0 };
    SurfaceInfoMetal mt = { 0 };
    switch (w->system) {
    case KLY_WINDOW_WIN32: /* hinstance, hwnd */
        pp = (SurfaceInfoPtrPair){ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, w->display, w->window };
        fn_name = "vkCreateWin32SurfaceKHR";
        info = &pp;
        break;
    case KLY_WINDOW_WAYLAND: /* wl_display, wl_surface */
        pp = (SurfaceInfoPtrPair){ VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, NULL, 0, w->display, w->window };
        fn_name = "vkCreateWaylandSurfaceKHR";
        info = &pp;
        break;
    case KLY_WINDOW_XLIB:
        xl = (SurfaceInfoXlib){ VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR, NULL, 0, w->display,
                                (unsigned long)w->window_id };
        fn_name = "vkCreateXlibSurfaceKHR";
        info = &xl;
        break;
    case KLY_WINDOW_XCB:
        xc = (SurfaceInfoXcb){ VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR, NULL, 0, w->display,
                               (uint32_t)w->window_id };
        fn_name = "vkCreateXcbSurfaceKHR";
        info = &xc;
        break;
    case KLY_WINDOW_METAL:
        mt = (SurfaceInfoMetal){ VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT, NULL, 0, w->window };
        fn_name = "vkCreateMetalSurfaceEXT";
        info = &mt;
        break;
    default: return VK_NULL_HANDLE;
    }
    if (w->system != rhi->desc.window_system) {
        kly_log_error("rhi: window system %d was not enabled at device creation", (int)w->system);
        return VK_NULL_HANDLE;
    }
    CreateSurfaceFn fn = (CreateSurfaceFn)vkGetInstanceProcAddr(rhi->instance, fn_name);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!fn || fn(rhi->instance, info, NULL, &s) != VK_SUCCESS) {
        kly_log_error("rhi: %s failed", fn_name);
        return VK_NULL_HANDLE;
    }
    return s;
}

#define SC_MAX_IMAGES 8u

struct KlySwapchain {
    KlyRhi *rhi;
    KlySwapchainDesc desc;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat vk_format;
    KlyFormat format;
    uint32_t width, height;
    uint32_t image_count;
    VkImage images[SC_MAX_IMAGES];
    KlyTexture textures[SC_MAX_IMAGES];
    VkSemaphore acquire[KLY_MAX_FRAMES_IN_FLIGHT];
    VkSemaphore present[SC_MAX_IMAGES];
    uint32_t current;
    uint32_t acquire_slot;
    VkPresentModeKHR present_mode;
    bool vsync_optional; /* the surface offers MAILBOX or IMMEDIATE */
    bool acquired, submitted;
};

static void destroy_images(KlySwapchain *sc) {
    KlyRhi *rhi = sc->rhi;
    for (uint32_t i = 0; i < sc->image_count; i++) {
        kly_rhi_texture_destroy(rhi, sc->textures[i]);
        sc->textures[i] = (KlyTexture){ 0 };
    }
}

static bool build(KlySwapchain *sc, uint32_t width, uint32_t height) {
    KlyRhi *rhi = sc->rhi;
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(rhi->phys, sc->surface, &caps) != VK_SUCCESS) return false;
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(rhi->phys, sc->surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    nf = KLY_MIN(nf, 64u);
    vkGetPhysicalDeviceSurfaceFormatsKHR(rhi->phys, sc->surface, &nf, fmts);
    VkSurfaceFormatKHR chosen = nf ? fmts[0] : (VkSurfaceFormatKHR){ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
    for (uint32_t i = 0; i < nf; i++) {
        VkFormat want = sc->desc.srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
        if (fmts[i].format == want && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) chosen = fmts[i];
    }
    uint32_t np = 0;
    VkPresentModeKHR modes[16];
    vkGetPhysicalDeviceSurfacePresentModesKHR(rhi->phys, sc->surface, &np, NULL);
    np = KLY_MIN(np, 16u);
    vkGetPhysicalDeviceSurfacePresentModesKHR(rhi->phys, sc->surface, &np, modes);
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR, unsynced = VK_PRESENT_MODE_FIFO_KHR; /* FIFO: always available */
    for (uint32_t i = 0; i < np; i++) {
        if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) unsynced = modes[i];
        if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR && unsynced != VK_PRESENT_MODE_MAILBOX_KHR) unsynced = modes[i];
    }
    if (!sc->desc.vsync) mode = unsynced;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX) {
        ext.width = KLY_CLAMP(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        ext.height = KLY_CLAMP(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (ext.width == 0 || ext.height == 0) return false; /* minimised */
    uint32_t count = KLY_MAX(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount) count = KLY_MIN(count, caps.maxImageCount);
    count = KLY_MIN(count, SC_MAX_IMAGES);
    VkSwapchainKHR old = sc->swapchain;
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = sc->surface,
        .minImageCount = count,
        .imageFormat = chosen.format,
        .imageColorSpace = chosen.colorSpace,
        .imageExtent = ext,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = mode,
        .clipped = VK_TRUE,
        .oldSwapchain = old,
    };
    /* Everything is built on the side, so a failure leaves the swapchain as
     * it was (images, format, size; a retired old swapchain only reports
     * out of date on acquire, and the next resize tries again). */
    VkSwapchainKHR fresh = VK_NULL_HANDLE;
    VkResult cr = vkCreateSwapchainKHR(rhi->device, &ci, NULL, &fresh);
    if (cr != VK_SUCCESS) {
        kly_log_warn("rhi: swapchain rebuild (%ux%u, format %d, %u images, mode %d) failed (VkResult %d; surface "
                     "usage 0x%x, alpha 0x%x, images %u..%u); keeping the previous one",
                     ext.width, ext.height, (int)chosen.format, count, (int)mode, (int)cr,
                     (unsigned)caps.supportedUsageFlags, (unsigned)caps.supportedCompositeAlpha, caps.minImageCount,
                     caps.maxImageCount);
        return false;
    }
    uint32_t image_count = 0;
    VkImage images[SC_MAX_IMAGES];
    vkGetSwapchainImagesKHR(rhi->device, fresh, &image_count, NULL);
    image_count = KLY_MIN(image_count, SC_MAX_IMAGES);
    if (!image_count || vkGetSwapchainImagesKHR(rhi->device, fresh, &image_count, images) < 0) {
        vkDestroySwapchainKHR(rhi->device, fresh, NULL);
        kly_log_warn("rhi: swapchain rebuild returned no images; keeping the previous one");
        return false;
    }
    if (old) {
        vkDeviceWaitIdle(rhi->device);
        destroy_images(sc);
        vkDestroySwapchainKHR(rhi->device, old, NULL);
    }
    sc->swapchain = fresh;
    sc->present_mode = mode;
    sc->vsync_optional = unsynced != VK_PRESENT_MODE_FIFO_KHR;
    sc->vk_format = chosen.format;
    sc->format = vk_format_from_vk(chosen.format);
    sc->width = ext.width;
    sc->height = ext.height;
    sc->image_count = image_count;
    memcpy(sc->images, images, sizeof(VkImage) * image_count);
    KlyTextureDesc td = {
        .type = KLY_TEXTURE_2D,
        .format = sc->format,
        .width = ext.width,
        .height = ext.height,
        .usage = KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_TRANSFER_DST,
        .name = "swapchain",
    };
    for (uint32_t i = 0; i < sc->image_count; i++) sc->textures[i] = vk_texture_wrap(rhi, sc->images[i], &td);
    return true;
}

KlySwapchain *kly_rhi_swapchain_create(KlyRhi *rhi, const KlySwapchainDesc *desc) {
    KlySwapchain *sc = KLY_NEW(KlySwapchain);
    sc->rhi = rhi;
    sc->desc = *desc;
    sc->surface = create_surface(rhi, &desc->window);
    VkBool32 supported = VK_FALSE;
    if (sc->surface)
        vkGetPhysicalDeviceSurfaceSupportKHR(rhi->phys, rhi->queues[0].family, sc->surface, &supported);
    if (!supported) {
        kly_log_error("rhi: the graphics queue cannot present to this surface");
        kly_rhi_swapchain_destroy(rhi, sc);
        return NULL;
    }
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) vkCreateSemaphore(rhi->device, &si, NULL, &sc->acquire[i]);
    for (uint32_t i = 0; i < SC_MAX_IMAGES; i++) vkCreateSemaphore(rhi->device, &si, NULL, &sc->present[i]);
    if (!build(sc, desc->width, desc->height)) {
        kly_rhi_swapchain_destroy(rhi, sc);
        return NULL;
    }
    return sc;
}

void kly_rhi_swapchain_destroy(KlyRhi *rhi, KlySwapchain *sc) {
    if (!sc) return;
    vkDeviceWaitIdle(rhi->device);
    destroy_images(sc);
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        if (sc->acquire[i]) vkDestroySemaphore(rhi->device, sc->acquire[i], NULL);
    }
    for (uint32_t i = 0; i < SC_MAX_IMAGES; i++) {
        if (sc->present[i]) vkDestroySemaphore(rhi->device, sc->present[i], NULL);
    }
    if (sc->swapchain) vkDestroySwapchainKHR(rhi->device, sc->swapchain, NULL);
    if (sc->surface) vkDestroySurfaceKHR(rhi->instance, sc->surface, NULL);
    kly_free(sc);
}

bool kly_rhi_swapchain_resize(KlyRhi *rhi, KlySwapchain *sc, uint32_t width, uint32_t height) {
    (void)rhi;
    return build(sc, width, height);
}

bool kly_rhi_swapchain_set_vsync(KlyRhi *rhi, KlySwapchain *sc, bool vsync) {
    (void)rhi;
    if (sc->desc.vsync == vsync) return true;
    sc->desc.vsync = vsync;
    if (build(sc, sc->width, sc->height)) return true;
    sc->desc.vsync = !vsync; /* the old swapchain (and mode) is still in place */
    return false;
}

bool kly_rhi_swapchain_vsync(const KlySwapchain *sc) { return sc->present_mode == VK_PRESENT_MODE_FIFO_KHR; }

bool kly_rhi_swapchain_vsync_optional(const KlySwapchain *sc) { return sc->vsync_optional; }

KlyFormat kly_rhi_swapchain_format(const KlySwapchain *sc) { return sc->format; }

KlyTexture kly_rhi_swapchain_acquire(KlyRhi *rhi, KlySwapchain *sc) {
    sc->acquire_slot = kly_rhi_frame_slot(rhi);
    VkResult r = vkAcquireNextImageKHR(rhi->device, sc->swapchain, UINT64_MAX, sc->acquire[sc->acquire_slot],
                                       VK_NULL_HANDLE, &sc->current);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return (KlyTexture){ 0 };
    sc->acquired = true;
    sc->submitted = false;
    return sc->textures[sc->current];
}

bool vk_swapchain_submit_info(KlySwapchain *sc, VkSemaphoreSubmitInfo *wait, VkSemaphoreSubmitInfo *signal);
bool vk_swapchain_submit_info(KlySwapchain *sc, VkSemaphoreSubmitInfo *wait, VkSemaphoreSubmitInfo *signal) {
    if (!sc->acquired || sc->submitted) return false;
    *wait = (VkSemaphoreSubmitInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = sc->acquire[sc->acquire_slot],
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    *signal = (VkSemaphoreSubmitInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = sc->present[sc->current],
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    sc->submitted = true;
    return true;
}

bool kly_rhi_swapchain_present(KlyRhi *rhi, KlySwapchain *sc) {
    if (!sc->acquired || !sc->submitted) return false;
    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &sc->present[sc->current],
        .swapchainCount = 1,
        .pSwapchains = &sc->swapchain,
        .pImageIndices = &sc->current,
    };
    VkPhysQueue *q = &rhi->queues[0];
    kly_mutex_lock(&q->lock);
    VkResult r = vkQueuePresentKHR(q->queue, &pi);
    kly_mutex_unlock(&q->lock);
    sc->acquired = false;
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}
