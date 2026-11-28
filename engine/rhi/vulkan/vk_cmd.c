/* Vulkan backend: command lists, submission, recording, staging uploads, profiling. */
#include "vk_internal.h"

/* ---- Access mapping ------------------------------------------------------- */

#define GFX_SHADER_STAGES (VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT)
#define DEPTH_STAGES (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)

void vk_access_to_vk(uint32_t a, VkPipelineStageFlags2 *stages, VkAccessFlags2 *flags) {
    VkPipelineStageFlags2 s = 0;
    VkAccessFlags2 f = 0;
    if (a & KLY_RHI_ACCESS_INDIRECT) { s |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT; f |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT; }
    if (a & KLY_RHI_ACCESS_INDEX) { s |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT; f |= VK_ACCESS_2_INDEX_READ_BIT; }
    if (a & KLY_RHI_ACCESS_VERTEX) { s |= VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT; f |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT; }
    if (a & KLY_RHI_ACCESS_UNIFORM) { s |= GFX_SHADER_STAGES | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; f |= VK_ACCESS_2_UNIFORM_READ_BIT; }
    if (a & KLY_RHI_ACCESS_SHADER_READ) { s |= GFX_SHADER_STAGES; f |= VK_ACCESS_2_SHADER_READ_BIT; }
    if (a & KLY_RHI_ACCESS_SHADER_WRITE) { s |= GFX_SHADER_STAGES; f |= VK_ACCESS_2_SHADER_WRITE_BIT; }
    if (a & KLY_RHI_ACCESS_COMPUTE_READ) { s |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; f |= VK_ACCESS_2_SHADER_READ_BIT; }
    if (a & KLY_RHI_ACCESS_COMPUTE_WRITE) { s |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; f |= VK_ACCESS_2_SHADER_WRITE_BIT; }
    if (a & KLY_RHI_ACCESS_COLOR_TARGET) {
        s |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        f |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if (a & KLY_RHI_ACCESS_DEPTH_WRITE) {
        s |= DEPTH_STAGES;
        f |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    if (a & KLY_RHI_ACCESS_DEPTH_READ) { s |= DEPTH_STAGES; f |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT; }
    if (a & KLY_RHI_ACCESS_TRANSFER_READ) { s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; f |= VK_ACCESS_2_TRANSFER_READ_BIT; }
    if (a & KLY_RHI_ACCESS_TRANSFER_WRITE) { s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; f |= VK_ACCESS_2_TRANSFER_WRITE_BIT; }
    if (a & KLY_RHI_ACCESS_HOST_READ) { s |= VK_PIPELINE_STAGE_2_HOST_BIT; f |= VK_ACCESS_2_HOST_READ_BIT; }
    if (a & KLY_RHI_ACCESS_HOST_WRITE) { s |= VK_PIPELINE_STAGE_2_HOST_BIT; f |= VK_ACCESS_2_HOST_WRITE_BIT; }
    /* PRESENT: the presentation engine synchronises through the semaphore
     * the submit signals at ALL_COMMANDS. The layout transition into
     * PRESENT_SRC has to happen before that signal, so its second scope
     * must reach the stage the signal waits on (with no access: there is no
     * memory to make visible to the presentation engine). */
    if (a & KLY_RHI_ACCESS_PRESENT) s |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    *stages = s;
    *flags = f;
}

VkImageLayout vk_layout(KlyLayout l) {
    switch (l) {
    case KLY_LAYOUT_GENERAL: return VK_IMAGE_LAYOUT_GENERAL;
    case KLY_LAYOUT_COLOR_TARGET: return VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    case KLY_LAYOUT_DEPTH_TARGET: return VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    case KLY_LAYOUT_DEPTH_READ_ONLY: return VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
    case KLY_LAYOUT_SHADER_READ_ONLY: return VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
    case KLY_LAYOUT_TRANSFER_SRC: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case KLY_LAYOUT_TRANSFER_DST: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case KLY_LAYOUT_PRESENT: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    default: return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

/* Stages a queue cannot execute are dropped: compute and transfer queues see
 * only their own work, and cross-queue ordering comes from semaphores. */
static VkPipelineStageFlags2 queue_stage_mask(const KlyCmd *cmd) {
    if (cmd->queue == KLY_QUEUE_GRAPHICS || cmd->phys == 0) return ~(VkPipelineStageFlags2)0;
    VkPipelineStageFlags2 m = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
    if (cmd->queue == KLY_QUEUE_COMPUTE) m |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    return m;
}

static VkAccessFlags2 stage_access_mask(VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
    if (stages == 0) return 0;
    return access;
}

/* ---- Command lists ---------------------------------------------------------- */

static KlyCmd *cmd_acquire(KlyRhi *rhi, KlyQueue queue) {
    uint32_t phys = vk_phys_queue(rhi, queue);
    kly_mutex_lock(&rhi->cmd_lock);
    VkCmdList *list = &rhi->cmds[phys];
    KlyCmd *cmd = NULL;
    for (uint32_t i = 0; i < list->len && !cmd; i++) {
        KlyCmd *c = list->data[i];
        if (c->state == VK_CMD_FREE) cmd = c;
        else if (c->state == VK_CMD_SUBMITTED && vk_queue_completed(rhi, phys) >= c->submitted_value) cmd = c;
    }
    if (!cmd) {
        cmd = KLY_NEW(KlyCmd);
        VkCommandPoolCreateInfo pci = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex = rhi->queues[phys].family,
        };
        VK_CHECK(vkCreateCommandPool(rhi->device, &pci, NULL, &cmd->pool));
        VkCommandBufferAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = cmd->pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VK_CHECK(vkAllocateCommandBuffers(rhi->device, &ai, &cmd->cb));
        kly_vec_push(list, cmd);
    } else {
        vkResetCommandPool(rhi->device, cmd->pool, 0);
    }
    cmd->state = VK_CMD_RECORDING;
    kly_mutex_unlock(&rhi->cmd_lock);
    cmd->rhi = rhi;
    cmd->queue = queue;
    cmd->phys = phys;
    cmd->bound_point = VK_PIPELINE_BIND_POINT_MAX_ENUM;
    cmd->rendering = false;
    cmd->profile_depth = 0;
    cmd->frame = rhi->frame_index;
    return cmd;
}

KlyCmd *kly_rhi_cmd_begin(KlyRhi *rhi, KlyQueue queue) {
    KlyCmd *cmd = cmd_acquire(rhi, queue);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(cmd->cb, &bi));
    /* The bindless heap is bound once per list, for every bind point the queue has. */
    bool graphics = cmd->phys == vk_phys_queue(rhi, KLY_QUEUE_GRAPHICS);
    if (queue != KLY_QUEUE_TRANSFER || graphics) {
        vkCmdBindDescriptorSets(cmd->cb, VK_PIPELINE_BIND_POINT_COMPUTE, rhi->layout, 0, 1, &rhi->heap, 0, NULL);
        if (graphics)
            vkCmdBindDescriptorSets(cmd->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rhi->layout, 0, 1, &rhi->heap, 0, NULL);
    }
    return cmd;
}

KlyQueue kly_cmd_queue(const KlyCmd *cmd) { return cmd->queue; }

void vk_cmd_lists_destroy(KlyRhi *rhi) {
    for (uint32_t q = 0; q < VK_MAX_PHYS_QUEUES; q++) {
        kly_vec_foreach(KlyCmd *, it, &rhi->cmds[q]) {
            vkDestroyCommandPool(rhi->device, (*it)->pool, NULL);
            kly_free(*it);
        }
        kly_vec_free(&rhi->cmds[q]);
    }
}

/* Swapchain hooks (vk_swapchain.c). */
bool vk_swapchain_submit_info(KlySwapchain *sc, VkSemaphoreSubmitInfo *wait, VkSemaphoreSubmitInfo *signal);

KlySyncPoint kly_rhi_submit(KlyRhi *rhi, const KlySubmitDesc *d) {
    if (!d || d->cmd_count == 0) return (KlySyncPoint){ 0, 0 };
    KlyQueue queue = d->cmds[0]->queue;
    uint32_t phys = d->cmds[0]->phys;
    VkCommandBufferSubmitInfo cbs_local[16];
    VkCommandBufferSubmitInfo *cbs = d->cmd_count <= KLY_ARRAY_COUNT(cbs_local) ? cbs_local
                                                                               : KLY_NEW_ARRAY(VkCommandBufferSubmitInfo, d->cmd_count);
    for (uint32_t i = 0; i < d->cmd_count; i++) {
        KlyCmd *c = d->cmds[i];
        KLY_CHECK(c->state == VK_CMD_RECORDING && c->phys == phys);
        if (c->rendering) kly_log_error("rhi: submitting a command list inside begin_rendering");
        if (c->profile_depth) kly_log_error("rhi: submitting a command list with open profile scopes");
        VK_CHECK(vkEndCommandBuffer(c->cb));
        cbs[i] = (VkCommandBufferSubmitInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = c->cb };
    }
    /* Timeline values are monotonic, so any number of waits collapses to the
     * largest value per physical queue (plus the swapchain's semaphore). */
    VkSemaphoreSubmitInfo waits[VK_MAX_PHYS_QUEUES + 1], signals[2];
    uint64_t wait_value[VK_MAX_PHYS_QUEUES] = { 0 };
    uint32_t nw = 0, ns = 0;
    for (uint32_t i = 0; i < d->wait_count; i++) {
        KlySyncPoint w = d->waits[i];
        uint32_t wq = vk_phys_queue(rhi, (KlyQueue)w.queue);
        if (w.value == 0 || wq == phys) continue; /* same queue: submission order suffices */
        wait_value[wq] = KLY_MAX(wait_value[wq], w.value);
    }
    for (uint32_t q = 0; q < VK_MAX_PHYS_QUEUES; q++) {
        if (!wait_value[q]) continue;
        waits[nw++] = (VkSemaphoreSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = rhi->queues[q].timeline,
            .value = wait_value[q],
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
    }
    VkPhysQueue *q = &rhi->queues[phys];
    kly_mutex_lock(&q->lock);
    uint64_t value = ++q->next_value;
    signals[ns++] = (VkSemaphoreSubmitInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = q->timeline,
        .value = value,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    if (d->swapchain && vk_swapchain_submit_info(d->swapchain, &waits[nw], &signals[ns])) {
        nw++;
        ns++;
    }
    VkSubmitInfo2 si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = nw,
        .pWaitSemaphoreInfos = waits,
        .commandBufferInfoCount = d->cmd_count,
        .pCommandBufferInfos = cbs,
        .signalSemaphoreInfoCount = ns,
        .pSignalSemaphoreInfos = signals,
    };
    VK_CHECK(vkQueueSubmit2(q->queue, 1, &si, VK_NULL_HANDLE));
    kly_mutex_unlock(&q->lock);
    if (cbs != cbs_local) kly_free(cbs);
    kly_mutex_lock(&rhi->cmd_lock);
    for (uint32_t i = 0; i < d->cmd_count; i++) {
        d->cmds[i]->state = VK_CMD_SUBMITTED;
        d->cmds[i]->submitted_value = value;
    }
    kly_mutex_unlock(&rhi->cmd_lock);
    return (KlySyncPoint){ (uint32_t)queue, value };
}

/* ---- Barriers and rendering -------------------------------------------------------- */

void kly_cmd_barriers(KlyCmd *cmd, const KlyBarrier *bs, uint32_t count) {
    vk_cmd_barriers_layouts(cmd, bs, NULL, NULL, count);
}

/* Queue family ownership transfer to / from outside the device, in
 * VK_IMAGE_LAYOUT_GENERAL (external textures, see rhi.h). */
static void external_transfer(KlyCmd *cmd, KlyTexture tex, uint32_t access, bool release) {
    KlyRhi *rhi = cmd->rhi;
    VkTextureRes *t = vk_texture(rhi, tex);
    if (!t || !t->external) return;
    VkPipelineStageFlags2 st;
    VkAccessFlags2 ac;
    vk_access_to_vk(access, &st, &ac);
    uint32_t family = rhi->queues[cmd->phys].family;
    VkImageLayout layout = vk_layout(kly_access_layout(access));
    VkImageMemoryBarrier2 b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = release ? st : VK_PIPELINE_STAGE_2_NONE,
        .srcAccessMask = release ? ac : 0,
        .dstStageMask = release ? VK_PIPELINE_STAGE_2_NONE : st,
        .dstAccessMask = release ? 0 : ac,
        .oldLayout = release ? layout : VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = release ? VK_IMAGE_LAYOUT_GENERAL : layout,
        .srcQueueFamilyIndex = release ? family : VK_QUEUE_FAMILY_EXTERNAL,
        .dstQueueFamilyIndex = release ? VK_QUEUE_FAMILY_EXTERNAL : family,
        .image = t->image,
        .subresourceRange = { t->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS },
    };
    VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                            .pImageMemoryBarriers = &b };
    vkCmdPipelineBarrier2(cmd->cb, &di);
}

void kly_cmd_external_release(KlyCmd *cmd, KlyTexture t, uint32_t before) { external_transfer(cmd, t, before, true); }
void kly_cmd_external_acquire(KlyCmd *cmd, KlyTexture t, uint32_t after) { external_transfer(cmd, t, after, false); }

static void flush_barriers(KlyCmd *cmd, const VkImageMemoryBarrier2 *img, uint32_t ni, const VkBufferMemoryBarrier2 *buf,
                           uint32_t nb, const VkMemoryBarrier2 *mem, uint32_t nm) {
    if (ni + nb + nm == 0) return;
    VkDependencyInfo di = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = nm,
        .pMemoryBarriers = mem,
        .bufferMemoryBarrierCount = nb,
        .pBufferMemoryBarriers = buf,
        .imageMemoryBarrierCount = ni,
        .pImageMemoryBarriers = img,
    };
    vkCmdPipelineBarrier2(cmd->cb, &di);
}

void vk_cmd_barriers_layouts(KlyCmd *cmd, const KlyBarrier *bs, const KlyLayout *old_layouts,
                             const KlyLayout *new_layouts, uint32_t count) {
    KlyRhi *rhi = cmd->rhi;
    VkImageMemoryBarrier2 img[32];
    VkBufferMemoryBarrier2 buf[32];
    VkMemoryBarrier2 mem[4];
    uint32_t ni = 0, nb = 0, nm = 0;
    VkPipelineStageFlags2 qmask = queue_stage_mask(cmd);
    for (uint32_t i = 0; i < count; i++) {
        const KlyBarrier *b = &bs[i];
        VkPipelineStageFlags2 ss, ds;
        VkAccessFlags2 sa, da;
        vk_access_to_vk(b->before, &ss, &sa);
        vk_access_to_vk(b->after, &ds, &da);
        if (b->discard && b->before == KLY_RHI_ACCESS_NONE) {
            /* Unknown previous user (memory reused from an earlier frame or
             * another resource): wait for all earlier work on this queue. */
            ss = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            sa = VK_ACCESS_2_MEMORY_WRITE_BIT;
        }
        ss &= qmask;
        ds &= qmask;
        sa = stage_access_mask(ss, sa);
        da = stage_access_mask(ds, da);
        /* full arrays are flushed, so any number of barriers can be recorded */
        if (ni == KLY_ARRAY_COUNT(img) || nb == KLY_ARRAY_COUNT(buf) || nm == KLY_ARRAY_COUNT(mem)) {
            flush_barriers(cmd, img, ni, buf, nb, mem, nm);
            ni = nb = nm = 0;
        }
        if (b->texture.id) {
            VkTextureRes *t = vk_texture(rhi, b->texture);
            if (!t) continue;
            img[ni++] = (VkImageMemoryBarrier2){
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = ss,
                .srcAccessMask = sa,
                .dstStageMask = ds,
                .dstAccessMask = da,
                .oldLayout = b->discard     ? VK_IMAGE_LAYOUT_UNDEFINED
                             : old_layouts ? vk_layout(old_layouts[i])
                                           : vk_layout(kly_access_layout(b->before)),
                .newLayout = vk_layout(new_layouts ? new_layouts[i] : kly_access_layout(b->after)),
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = t->image,
                .subresourceRange = { t->aspect, b->base_mip, b->mip_count ? b->mip_count : VK_REMAINING_MIP_LEVELS,
                                      b->base_layer, b->layer_count ? b->layer_count : VK_REMAINING_ARRAY_LAYERS },
            };
        } else if (b->buffer.id) {
            VkBufferRes *r = vk_buffer(rhi, b->buffer);
            if (!r) continue;
            buf[nb++] = (VkBufferMemoryBarrier2){
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                .srcStageMask = ss,
                .srcAccessMask = sa,
                .dstStageMask = ds,
                .dstAccessMask = da,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = r->buffer,
                .offset = 0,
                .size = VK_WHOLE_SIZE,
            };
        } else {
            mem[nm++] = (VkMemoryBarrier2){
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                .srcStageMask = ss,
                .srcAccessMask = sa,
                .dstStageMask = ds,
                .dstAccessMask = da,
            };
        }
    }
    flush_barriers(cmd, img, ni, buf, nb, mem, nm);
}

static VkAttachmentLoadOp load_op(KlyLoadOp l) {
    return l == KLY_LOAD_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD
           : l == KLY_LOAD_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                 : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

void kly_cmd_begin_rendering(KlyCmd *cmd, const KlyRenderingDesc *d) {
    KlyRhi *rhi = cmd->rhi;
    VkRenderingAttachmentInfo colors[KLY_MAX_COLOR_TARGETS], depth, stencil;
    uint32_t w = 0, h = 0;
    uint32_t nc = KLY_MIN(d->color_count, KLY_MAX_COLOR_TARGETS);
    for (uint32_t i = 0; i < nc; i++) {
        const KlyColorAttachment *a = &d->colors[i];
        VkTextureRes *t = vk_texture(rhi, a->texture);
        colors[i] = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        if (!t) continue;
        if (!w) { w = t->desc.width; h = t->desc.height; }
        colors[i].imageView = t->view;
        colors[i].imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
        colors[i].loadOp = load_op(a->load);
        colors[i].storeOp = a->store == KLY_STORE_STORE ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        memcpy(colors[i].clearValue.color.float32, a->clear, sizeof a->clear);
    }
    VkRenderingInfo ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .layerCount = 1,
        .colorAttachmentCount = nc,
        .pColorAttachments = colors,
    };
    VkTextureRes *dt = vk_texture(rhi, d->depth.texture);
    if (dt) {
        if (!w) { w = dt->desc.width; h = dt->desc.height; }
        depth = (VkRenderingAttachmentInfo){
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = dt->view,
            .imageLayout = d->depth.read_only ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
            .loadOp = load_op(d->depth.load),
            /* A read-only attachment must neither store nor discard. */
            .storeOp = d->depth.read_only               ? VK_ATTACHMENT_STORE_OP_NONE
                       : d->depth.store == KLY_STORE_STORE ? VK_ATTACHMENT_STORE_OP_STORE
                                                           : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .clearValue.depthStencil = { d->depth.clear_depth, d->depth.clear_stencil },
        };
        ri.pDepthAttachment = &depth;
        if (dt->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
            stencil = depth;
            ri.pStencilAttachment = &stencil;
        }
    }
    KlyRect area = d->area;
    if (area.width == 0) area = (KlyRect){ 0, 0, w, h };
    ri.renderArea = (VkRect2D){ { area.x, area.y }, { area.width, area.height } };
    vkCmdBeginRendering(cmd->cb, &ri);
    cmd->rendering = true;
    kly_cmd_set_viewport(cmd, (float)area.x, (float)area.y, (float)area.width, (float)area.height, 0.0f, 1.0f);
    kly_cmd_set_scissor(cmd, area);
}

void kly_cmd_end_rendering(KlyCmd *cmd) {
    vkCmdEndRendering(cmd->cb);
    cmd->rendering = false;
}

void kly_cmd_set_viewport(KlyCmd *cmd, float x, float y, float w, float h, float mind, float maxd) {
    VkViewport vp = { x, y, w, h, mind, maxd };
    vkCmdSetViewport(cmd->cb, 0, 1, &vp);
}

void kly_cmd_set_scissor(KlyCmd *cmd, KlyRect r) {
    VkRect2D sc = { { r.x, r.y }, { r.width, r.height } };
    vkCmdSetScissor(cmd->cb, 0, 1, &sc);
}

void kly_cmd_bind_pipeline(KlyCmd *cmd, KlyPipeline p) {
    VkPipelineRes *r = vk_pipeline(cmd->rhi, p);
    if (!r) {
        kly_log_error("rhi: binding a stale pipeline handle %08x", p.id);
        return;
    }
    vkCmdBindPipeline(cmd->cb, r->bind_point, r->pipeline);
    cmd->bound_point = r->bind_point;
}

void kly_cmd_push_constants(KlyCmd *cmd, const void *data, uint32_t size, uint32_t offset) {
    KLY_CHECK(offset + size <= KLY_PUSH_CONSTANT_SIZE);
    vkCmdPushConstants(cmd->cb, cmd->rhi->layout, VK_SHADER_STAGE_ALL, offset, size, data);
}

void kly_cmd_bind_index_buffer(KlyCmd *cmd, KlyBuffer b, uint64_t offset, bool u16) {
    VkBufferRes *r = vk_buffer(cmd->rhi, b);
    if (r) vkCmdBindIndexBuffer(cmd->cb, r->buffer, offset, u16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
}

void kly_cmd_bind_vertex_buffer(KlyCmd *cmd, uint32_t binding, KlyBuffer b, uint64_t offset) {
    VkBufferRes *r = vk_buffer(cmd->rhi, b);
    if (r) vkCmdBindVertexBuffers(cmd->cb, binding, 1, &r->buffer, &offset);
}

void kly_cmd_draw(KlyCmd *cmd, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    vkCmdDraw(cmd->cb, vc, ic, fv, fi);
}

void kly_cmd_draw_indexed(KlyCmd *cmd, uint32_t n, uint32_t ic, uint32_t first, int32_t vo, uint32_t fi) {
    vkCmdDrawIndexed(cmd->cb, n, ic, first, vo, fi);
}

void kly_cmd_draw_indexed_indirect(KlyCmd *cmd, KlyBuffer args, uint64_t offset, uint32_t count, uint32_t stride) {
    VkBufferRes *r = vk_buffer(cmd->rhi, args);
    if (r) vkCmdDrawIndexedIndirect(cmd->cb, r->buffer, offset, count, stride ? stride : sizeof(KlyDrawIndexedIndirect));
}

void kly_cmd_draw_indexed_indirect_count(KlyCmd *cmd, KlyBuffer args, uint64_t offset, KlyBuffer count,
                                         uint64_t count_offset, uint32_t max_draws, uint32_t stride) {
    VkBufferRes *a = vk_buffer(cmd->rhi, args), *c = vk_buffer(cmd->rhi, count);
    if (a && c)
        vkCmdDrawIndexedIndirectCount(cmd->cb, a->buffer, offset, c->buffer, count_offset, max_draws,
                                      stride ? stride : sizeof(KlyDrawIndexedIndirect));
}

void kly_cmd_dispatch(KlyCmd *cmd, uint32_t x, uint32_t y, uint32_t z) {
    if (x && y && z) vkCmdDispatch(cmd->cb, x, y, z);
}

void kly_cmd_dispatch_indirect(KlyCmd *cmd, KlyBuffer args, uint64_t offset) {
    VkBufferRes *r = vk_buffer(cmd->rhi, args);
    if (r) vkCmdDispatchIndirect(cmd->cb, r->buffer, offset);
}

void kly_cmd_copy_buffer(KlyCmd *cmd, KlyBuffer src, uint64_t so, KlyBuffer dst, uint64_t dof, uint64_t size) {
    VkBufferRes *s = vk_buffer(cmd->rhi, src), *d = vk_buffer(cmd->rhi, dst);
    if (!s || !d || size == 0) return;
    VkBufferCopy c = { so, dof, size };
    vkCmdCopyBuffer(cmd->cb, s->buffer, d->buffer, 1, &c);
}

static VkBufferImageCopy image_region(const VkTextureRes *t, uint64_t buffer_offset, uint32_t mip, uint32_t layer) {
    const KlyTextureDesc *d = &t->desc;
    bool is3d = d->type == KLY_TEXTURE_3D;
    return (VkBufferImageCopy){
        .bufferOffset = buffer_offset,
        .imageSubresource = { t->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : t->aspect, mip,
                              is3d ? 0 : layer, 1 },
        .imageExtent = { KLY_MAX(d->width >> mip, 1u), KLY_MAX(d->height >> mip, 1u),
                         is3d ? KLY_MAX(d->depth_or_layers >> mip, 1u) : 1u },
    };
}

void kly_cmd_copy_buffer_to_texture(KlyCmd *cmd, KlyBuffer src, uint64_t so, KlyTexture dst, uint32_t mip, uint32_t layer) {
    VkBufferRes *s = vk_buffer(cmd->rhi, src);
    VkTextureRes *t = vk_texture(cmd->rhi, dst);
    if (!s || !t) return;
    VkBufferImageCopy r = image_region(t, so, mip, layer);
    vkCmdCopyBufferToImage(cmd->cb, s->buffer, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
}

void kly_cmd_copy_texture_to_buffer(KlyCmd *cmd, KlyTexture src, uint32_t mip, uint32_t layer, KlyBuffer dst, uint64_t dof) {
    VkTextureRes *t = vk_texture(cmd->rhi, src);
    VkBufferRes *d = vk_buffer(cmd->rhi, dst);
    if (!t || !d) return;
    VkBufferImageCopy r = image_region(t, dof, mip, layer);
    vkCmdCopyImageToBuffer(cmd->cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->buffer, 1, &r);
}

void kly_cmd_copy_texture(KlyCmd *cmd, KlyTexture src, KlyTexture dst) {
    VkTextureRes *s = vk_texture(cmd->rhi, src), *d = vk_texture(cmd->rhi, dst);
    if (!s || !d || s->desc.width != d->desc.width || s->desc.height != d->desc.height || s->format != d->format) return;
    VkImageCopy c = {
        .srcSubresource = { s->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : s->aspect, 0, 0, 1 },
        .dstSubresource = { d->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : d->aspect, 0, 0, 1 },
        .extent = { s->desc.width, s->desc.height, 1 },
    };
    vkCmdCopyImage(cmd->cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
}

void kly_cmd_blit_texture(KlyCmd *cmd, KlyTexture src, KlyTexture dst) {
    VkTextureRes *s = vk_texture(cmd->rhi, src), *d = vk_texture(cmd->rhi, dst);
    if (!s || !d || s->desc.width != d->desc.width || s->desc.height != d->desc.height) return;
    if (!(s->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || !(d->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return;
    VkOffset3D end = { (int32_t)s->desc.width, (int32_t)s->desc.height, 1 };
    VkImageBlit b = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .srcOffsets = { { 0, 0, 0 }, end },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstOffsets = { { 0, 0, 0 }, end },
    };
    vkCmdBlitImage(cmd->cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &b, VK_FILTER_NEAREST);
}

void kly_cmd_fill_buffer(KlyCmd *cmd, KlyBuffer b, uint64_t offset, uint64_t size, uint32_t value) {
    VkBufferRes *r = vk_buffer(cmd->rhi, b);
    if (r && size) vkCmdFillBuffer(cmd->cb, r->buffer, offset, size == UINT64_MAX ? VK_WHOLE_SIZE : size, value);
}

/* ---- Staging uploads ----------------------------------------------------------------- */

/* Space in this frame's staging segment, or a one-off buffer when the
 * segment is full (destroyed once the frame completes). */
static bool staging_alloc(KlyCmd *cmd, uint64_t size, KlyBuffer *out_buf, uint64_t *out_off) {
    KlyRhi *rhi = cmd->rhi;
    uint64_t aligned = KLY_ALIGN_UP(size, 16ull);
    uint64_t off = atomic_fetch_add(&rhi->staging_used, aligned);
    if (off + aligned <= rhi->staging_segment) {
        *out_buf = rhi->staging;
        *out_off = (uint64_t)kly_rhi_frame_slot(rhi) * rhi->staging_segment + off;
        return true;
    }
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){
        .size = size, .usage = KLY_BUFFER_TRANSFER_SRC, .memory = KLY_MEMORY_UPLOAD, .name = "staging overflow" });
    if (!tmp.id) return false;
    *out_buf = tmp;
    *out_off = 0;
    return true;
}

static void *staging_ptr(KlyRhi *rhi, KlyBuffer b, uint64_t off) {
    if (b.id == rhi->staging.id) return rhi->staging_ptr + off;
    return (uint8_t *)kly_rhi_buffer_map(rhi, b) + off;
}

static void staging_done(KlyRhi *rhi, KlyBuffer b) {
    if (b.id != rhi->staging.id) kly_rhi_buffer_destroy(rhi, b);
}

/* Bytes one (mip, layer) copy of the texture reads or writes: a 3D mip is
 * copied whole, every slice of it. */
static uint64_t subresource_bytes(const VkTextureRes *t, uint32_t mip) {
    uint64_t n = kly_format_mip_bytes(t->desc.format, t->desc.width, t->desc.height, mip);
    if (t->desc.type == KLY_TEXTURE_3D) n *= KLY_MAX(t->desc.depth_or_layers >> mip, 1u);
    return n;
}

bool kly_cmd_upload_buffer(KlyCmd *cmd, KlyBuffer dst, uint64_t dof, const void *data, uint64_t size) {
    if (size == 0) return true;
    VkBufferRes *d = vk_buffer(cmd->rhi, dst);
    if (!d || dof > d->size || size > d->size - dof) return false;
    KlyBuffer sb;
    uint64_t so;
    if (!staging_alloc(cmd, size, &sb, &so)) return false;
    memcpy(staging_ptr(cmd->rhi, sb, so), data, size);
    kly_cmd_copy_buffer(cmd, sb, so, dst, dof, size);
    staging_done(cmd->rhi, sb);
    return true;
}

bool kly_cmd_upload_texture(KlyCmd *cmd, KlyTexture dst, uint32_t mip, uint32_t layer, const void *data, uint64_t size) {
    /* The copy reads the whole subresource from staging, whatever size says. */
    VkTextureRes *t = vk_texture(cmd->rhi, dst);
    if (!t || mip >= t->desc.mip_levels || size < subresource_bytes(t, mip)) return false;
    size = subresource_bytes(t, mip);
    KlyBuffer sb;
    uint64_t so;
    if (!staging_alloc(cmd, size, &sb, &so)) return false;
    memcpy(staging_ptr(cmd->rhi, sb, so), data, size);
    kly_cmd_copy_buffer_to_texture(cmd, sb, so, dst, mip, layer);
    staging_done(cmd->rhi, sb);
    return true;
}

bool kly_cmd_upload_texture_region(KlyCmd *cmd, KlyTexture dst, uint32_t mip, uint32_t layer, KlyRect rect,
                                   const void *data, uint64_t row_bytes) {
    VkTextureRes *t = vk_texture(cmd->rhi, dst);
    if (!t || !rect.width || !rect.height || rect.x < 0 || rect.y < 0) return false;
    if (t->desc.type == KLY_TEXTURE_3D || mip >= KLY_MAX(t->desc.mip_levels, 1u) || layer >= KLY_MAX(t->desc.depth_or_layers, 1u))
        return false; /* 2D (array) textures only */
    KlyFormatInfo fi = kly_format_info(t->desc.format);
    if (fi.compressed) return false; /* whole blocks only: use kly_cmd_upload_texture */
    uint32_t mw = KLY_MAX(t->desc.width >> mip, 1u), mh = KLY_MAX(t->desc.height >> mip, 1u);
    if ((uint32_t)rect.x + rect.width > mw || (uint32_t)rect.y + rect.height > mh) return false;
    uint64_t packed = (uint64_t)rect.width * fi.block_bytes, size = packed * rect.height;
    if (row_bytes < packed) return false;
    KlyBuffer sb;
    uint64_t so;
    if (!staging_alloc(cmd, size, &sb, &so)) return false;
    uint8_t *dstp = staging_ptr(cmd->rhi, sb, so);
    for (uint32_t y = 0; y < rect.height; y++) memcpy(dstp + y * packed, (const uint8_t *)data + y * row_bytes, packed);
    VkBufferRes *s = vk_buffer(cmd->rhi, sb);
    if (s) {
        VkBufferImageCopy r = image_region(t, so, mip, layer);
        r.imageOffset = (VkOffset3D){ rect.x, rect.y, 0 };
        r.imageExtent = (VkExtent3D){ rect.width, rect.height, 1 };
        vkCmdCopyBufferToImage(cmd->cb, s->buffer, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    }
    staging_done(cmd->rhi, sb);
    return s != NULL;
}

/* ---- Blocking transfers ------------------------------------------------------------- */

static KlyCmd *now_begin(KlyRhi *rhi) {
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    /* Order after everything previously submitted to the graphics queue. */
    KlyBarrier all = { .before = KLY_RHI_ACCESS_WRITE_MASK | KLY_RHI_ACCESS_READ_MASK, .after = KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_TRANSFER_WRITE };
    all.before &= ~(uint32_t)KLY_RHI_ACCESS_PRESENT;
    kly_cmd_barriers(cmd, &all, 1);
    return cmd;
}

static void now_end(KlyRhi *rhi, KlyCmd *cmd) {
    /* Make the copy visible to the host and to everything submitted later on
     * this queue (a barrier's second scope extends to later submissions; a
     * host wait alone gives no device-side visibility). */
    KlyBarrier after = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE,
                         .after = (KLY_RHI_ACCESS_READ_MASK | KLY_RHI_ACCESS_WRITE_MASK) & ~(uint32_t)KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &after, 1);
    KlySyncPoint p = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    kly_rhi_sync_wait(rhi, p);
}

/* Barrier over (mips, layer) of a texture; a texture that was never
 * written gets the whole range instead (see the blocking uploads). */
static KlyBarrier sub_range(VkTextureRes *t, KlyTexture tex, uint32_t mip, uint32_t mips, uint32_t layer) {
    KlyBarrier b = { .texture = tex };
    if (t->written) return b;
    t->written = true;
    b.base_mip = mip;
    b.mip_count = mips;
    b.base_layer = t->desc.type == KLY_TEXTURE_3D ? 0 : layer;
    b.layer_count = 1;
    return b;
}

bool kly_rhi_upload_buffer_now(KlyRhi *rhi, KlyBuffer dst, uint64_t offset, const void *data, uint64_t size) {
    VkBufferRes *r = vk_buffer(rhi, dst);
    if (!r || offset + size > r->size) return false;
    if (r->mapped) {
        memcpy((uint8_t *)r->mapped + offset, data, size);
        return true;
    }
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_UPLOAD, .name = "upload" });
    if (!tmp.id) return false;
    memcpy(kly_rhi_buffer_map(rhi, tmp), data, size);
    KlyCmd *cmd = now_begin(rhi);
    kly_cmd_copy_buffer(cmd, tmp, 0, dst, offset, size);
    now_end(rhi, cmd);
    kly_rhi_buffer_destroy(rhi, tmp);
    return true;
}

bool kly_rhi_upload_texture_region_now(KlyRhi *rhi, KlyTexture dst, uint32_t mip, uint32_t layer, KlyRect rect,
                                       const void *data, uint64_t row_bytes, uint32_t access, uint32_t final_access) {
    if (!vk_texture(rhi, dst)) return false;
    KlyCmd *cmd = now_begin(rhi);
    /* keeps the contents (no discard) unless nothing was ever written */
    KlyBarrier b = { .texture = dst, .before = access, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = access == KLY_RHI_ACCESS_NONE };
    kly_cmd_barriers(cmd, &b, 1);
    bool ok = kly_cmd_upload_texture_region(cmd, dst, mip, layer, rect, data, row_bytes);
    b = (KlyBarrier){ .texture = dst, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = final_access };
    kly_cmd_barriers(cmd, &b, 1);
    now_end(rhi, cmd);
    return ok;
}

bool kly_rhi_upload_texture_now(KlyRhi *rhi, KlyTexture dst, uint32_t mip, uint32_t layer, const void *data,
                                uint64_t size, uint32_t final_access) {
    VkTextureRes *t = vk_texture(rhi, dst);
    if (!t) return false;
    uint64_t need = subresource_bytes(t, mip);
    if (size < need) return false;
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = need, .memory = KLY_MEMORY_UPLOAD, .name = "upload" });
    if (!tmp.id) return false;
    memcpy(kly_rhi_buffer_map(rhi, tmp), data, need);
    KlyCmd *cmd = now_begin(rhi);
    /* Only this subresource is replaced; the first upload brings the rest
     * of a fresh texture into final_access too, so it is never sampled in
     * an undefined layout. */
    KlyBarrier b = sub_range(t, dst, mip, 1, layer);
    b.after = KLY_RHI_ACCESS_TRANSFER_WRITE;
    b.discard = true;
    kly_cmd_barriers(cmd, &b, 1);
    kly_cmd_copy_buffer_to_texture(cmd, tmp, 0, dst, mip, layer);
    b.before = KLY_RHI_ACCESS_TRANSFER_WRITE;
    b.after = final_access;
    b.discard = false;
    kly_cmd_barriers(cmd, &b, 1);
    now_end(rhi, cmd);
    kly_rhi_buffer_destroy(rhi, tmp);
    return true;
}

bool kly_rhi_upload_texture_mips_now(KlyRhi *rhi, KlyTexture dst, const void *const *data, const uint64_t *sizes,
                                     uint32_t count, uint32_t final_access) {
    VkTextureRes *t = vk_texture(rhi, dst);
    if (!t || !count || count > (t->desc.mip_levels ? t->desc.mip_levels : 1u) || t->desc.type == KLY_TEXTURE_3D) return false;
    uint64_t offsets[VK_MAX_MIPS], total = 0;
    for (uint32_t m = 0; m < count; m++) {
        uint64_t need = kly_format_mip_bytes(t->desc.format, t->desc.width, t->desc.height, m);
        if (sizes[m] < need) return false;
        offsets[m] = total;
        total = KLY_ALIGN_UP(total + need, 16ull);
    }
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = total, .memory = KLY_MEMORY_UPLOAD, .name = "upload mips" });
    if (!tmp.id) return false;
    uint8_t *map = kly_rhi_buffer_map(rhi, tmp);
    for (uint32_t m = 0; m < count; m++)
        memcpy(map + offsets[m], data[m], kly_format_mip_bytes(t->desc.format, t->desc.width, t->desc.height, m));
    KlyCmd *cmd = now_begin(rhi);
    KlyBarrier b = sub_range(t, dst, 0, count, 0);
    b.after = KLY_RHI_ACCESS_TRANSFER_WRITE;
    b.discard = true;
    kly_cmd_barriers(cmd, &b, 1);
    for (uint32_t m = 0; m < count; m++) kly_cmd_copy_buffer_to_texture(cmd, tmp, offsets[m], dst, m, 0);
    b.before = KLY_RHI_ACCESS_TRANSFER_WRITE;
    b.after = final_access;
    b.discard = false;
    kly_cmd_barriers(cmd, &b, 1);
    now_end(rhi, cmd);
    kly_rhi_buffer_destroy(rhi, tmp);
    return true;
}

bool kly_rhi_readback_buffer_now(KlyRhi *rhi, KlyBuffer src, uint64_t offset, void *out, uint64_t size) {
    VkBufferRes *r = vk_buffer(rhi, src);
    if (!r || offset + size > r->size) return false;
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "readback" });
    if (!tmp.id) return false;
    KlyCmd *cmd = now_begin(rhi);
    kly_cmd_copy_buffer(cmd, src, offset, tmp, 0, size);
    now_end(rhi, cmd);
    memcpy(out, kly_rhi_buffer_map(rhi, tmp), size);
    kly_rhi_buffer_destroy(rhi, tmp);
    return true;
}

bool kly_rhi_readback_texture_now(KlyRhi *rhi, KlyTexture src, uint32_t mip, uint32_t layer, uint32_t access,
                                  void *out, uint64_t size) {
    VkTextureRes *t = vk_texture(rhi, src);
    if (!t) return false;
    uint64_t need = subresource_bytes(t, mip); /* a 3D mip comes back whole */
    if (size < need) return false;
    KlyBuffer tmp = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = need, .memory = KLY_MEMORY_READBACK, .name = "readback" });
    if (!tmp.id) return false;
    KlyCmd *cmd = now_begin(rhi);
    KlyBarrier b = { .texture = src, .before = access, .after = KLY_RHI_ACCESS_TRANSFER_READ };
    kly_cmd_barriers(cmd, &b, 1);
    kly_cmd_copy_texture_to_buffer(cmd, src, mip, layer, tmp, 0);
    b = (KlyBarrier){ .texture = src, .before = KLY_RHI_ACCESS_TRANSFER_READ, .after = access };
    if (access != KLY_RHI_ACCESS_NONE) kly_cmd_barriers(cmd, &b, 1);
    now_end(rhi, cmd);
    memcpy(out, kly_rhi_buffer_map(rhi, tmp), need);
    kly_rhi_buffer_destroy(rhi, tmp);
    return true;
}

/* ---- Labels and profiling ------------------------------------------------------------ */

void kly_cmd_begin_label(KlyCmd *cmd, const char *name) {
    if (!cmd->rhi->debug_utils) return;
    VkDebugUtilsLabelEXT l = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = name };
    vkCmdBeginDebugUtilsLabelEXT(cmd->cb, &l);
}

void kly_cmd_end_label(KlyCmd *cmd) {
    if (cmd->rhi->debug_utils) vkCmdEndDebugUtilsLabelEXT(cmd->cb);
}

static bool cmd_can_time(const KlyCmd *cmd) {
    return cmd->rhi->info.timestamps && cmd->rhi->queues[cmd->phys].timestamps;
}

static uint32_t query_alloc(VkFrame *f) {
    uint32_t q = atomic_fetch_add(&f->query_next, 1);
    return q < VK_QUERIES_PER_FRAME ? q : UINT32_MAX;
}

void kly_cmd_profile_begin(KlyCmd *cmd, const char *name) {
    kly_cmd_begin_label(cmd, name);
    KLY_CHECK(cmd->profile_depth < VK_PROFILE_STACK);
    uint32_t rec = UINT32_MAX;
    if (cmd_can_time(cmd)) {
        VkFrame *f = &cmd->rhi->frames[cmd->frame % cmd->rhi->info.frames_in_flight];
        uint32_t q = query_alloc(f);
        if (q != UINT32_MAX) {
            vkCmdWriteTimestamp2(cmd->cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, f->queries, q);
            kly_mutex_lock(&f->scope_lock);
            rec = f->scopes.len;
            kly_vec_push(&f->scopes, ((VkScopeRecord){ name, cmd->profile_depth, cmd->queue, q, UINT32_MAX }));
            f->scopes_pending = true;
            kly_mutex_unlock(&f->scope_lock);
        }
    }
    cmd->profile_stack[cmd->profile_depth++] = rec;
}

void kly_cmd_profile_end(KlyCmd *cmd) {
    if (cmd->profile_depth == 0) return;
    uint32_t rec = cmd->profile_stack[--cmd->profile_depth];
    if (rec != UINT32_MAX) {
        VkFrame *f = &cmd->rhi->frames[cmd->frame % cmd->rhi->info.frames_in_flight];
        uint32_t q = query_alloc(f);
        if (q != UINT32_MAX) {
            vkCmdWriteTimestamp2(cmd->cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, f->queries, q);
            kly_mutex_lock(&f->scope_lock);
            f->scopes.data[rec].end_query = q;
            kly_mutex_unlock(&f->scope_lock);
        }
    }
    kly_cmd_end_label(cmd);
}

void vk_frame_resolve_scopes(KlyRhi *rhi, VkFrame *f) {
    if (!f->scopes_pending) return;
    kly_vec_clear(&rhi->scope_results);
    uint32_t used = KLY_MIN(atomic_load(&f->query_next), VK_QUERIES_PER_FRAME);
    uint64_t *stamps = KLY_NEW_ARRAY(uint64_t, used ? used : 1);
    bool ok = used == 0 || vkGetQueryPoolResults(rhi->device, f->queries, 0, used, sizeof(uint64_t) * used, stamps,
                                                 sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < f->scopes.len; i++) {
        VkScopeRecord *s = &f->scopes.data[i];
        if (s->end_query == UINT32_MAX) continue;
        double ns = (double)(stamps[s->end_query] - stamps[s->begin_query]) * rhi->info.timestamp_period_ns;
        kly_vec_push(&rhi->scope_results, ((KlyGpuScope){ s->name, s->depth, s->queue, ns / 1e6 }));
    }
    kly_free(stamps);
    kly_vec_clear(&f->scopes);
    if (used) vkResetQueryPool(rhi->device, f->queries, 0, used);
    atomic_store(&f->query_next, 0);
    f->scopes_pending = false;
}

uint32_t kly_rhi_gpu_scopes(KlyRhi *rhi, KlyGpuScope *out, uint32_t max) {
    uint32_t n = KLY_MIN(max, rhi->scope_results.len);
    if (out && n) memcpy(out, rhi->scope_results.data, n * sizeof *out);
    return out ? n : rhi->scope_results.len;
}
