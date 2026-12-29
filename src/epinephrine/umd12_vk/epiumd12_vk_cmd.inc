// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD - Command Allocator, Command List, Command Queue,
// Root Arguments, Dynamic Rendering, Draw/Dispatch, Clear, Copy, Barrier & Present.
// Included by epiumd12_vk_dev.cpp.

static void EnsureImageGeneral(EpiVk12Device* d, VkCommandBuffer cmd, EpiVk12Resource* r)
{
    if (!d || !cmd || !r || !r->img || r->imgInitialized) return;
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    b.srcAccessMask = 0;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = r->img;
    b.subresourceRange = { r->fmtInfo.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };

    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    d->vk.CmdPipelineBarrier2(cmd, &dep);
    r->imgInitialized = true;
}

static void EndRenderingIfActive(EpiVk12CommandList* cl)
{
    if (!cl || !cl->dev || !cl->recording || !cl->renderingActive) return;
    if (cl->activeOccHeap && cl->activeOccHeap->pool && cl->activeOccStartedInVk) {
        cl->dev->vk.CmdEndQuery(cl->cmd, cl->activeOccHeap->pool, cl->activeOccIndex);
        cl->activeOccStartedInVk = false;
        cl->activeOccCompletedAny = true;
    }
    cl->dev->vk.CmdEndRendering(cl->cmd);
    cl->renderingActive = false;
}

static uint64_t NextSurfaceStamp()
{
    static volatile LONG s_StampSeq = 0;
    return ((uint64_t)GetCurrentProcessId() << 32) | (uint32_t)InterlockedIncrement(&s_StampSeq);
}

static void RecordKmdPublish(EpiVk12Device* d, VkCommandBuffer cmd, EpiVk12Resource* r)
{
    if (!d || !cmd || !r || !r->img || !r->kmdBuf) return;
    EnsureImageGeneral(d, cmd, r);

    VkImageMemoryBarrier2 ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    ib.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    ib.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = r->img;
    ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &ib;
    d->vk.CmdPipelineBarrier2(cmd, &dep);

    VkBufferImageCopy reg = {};
    reg.bufferOffset = 0;
    reg.bufferRowLength = r->fmtInfo.blockBytes ? (r->kmdPitch / r->fmtInfo.blockBytes) : 0u;
    reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    reg.imageExtent = { (uint32_t)(r->desc.Width ? r->desc.Width : 1u), r->desc.Height ? r->desc.Height : 1u, 1u };
    d->vk.CmdCopyImageToBuffer(cmd, r->img, VK_IMAGE_LAYOUT_GENERAL, r->kmdBuf, 1, &reg);

    if (r->trailer && r->kmdMap) {
        // Order pixel copy before trailer stamp update so readers never observe a new stamp with stale pixels.
        VkBufferMemoryBarrier2 bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2 };
        bb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        bb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        bb.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        bb.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.buffer = r->kmdBuf;
        bb.offset = 0;
        bb.size = VK_WHOLE_SIZE;
        VkDependencyInfo stampDep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        stampDep.bufferMemoryBarrierCount = 1;
        stampDep.pBufferMemoryBarriers = &bb;
        d->vk.CmdPipelineBarrier2(cmd, &stampDep);

        const uint64_t stamp = NextSurfaceStamp();
        const uint64_t at = (uint64_t)(reinterpret_cast<uint8_t*>(r->trailer) - r->kmdMap) + offsetof(EPI_SURFACE_TRAILER, Stamp);
        d->vk.CmdUpdateBuffer(cmd, r->kmdBuf, at, sizeof(stamp), &stamp);
    }

    // Flush GPU transfer writes out to memory visible to DWM / scanout / host readers.
    VkMemoryBarrier2 flushMb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    flushMb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    flushMb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    flushMb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
    flushMb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo flushDep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    flushDep.memoryBarrierCount = 1;
    flushDep.pMemoryBarriers = &flushMb;
    d->vk.CmdPipelineBarrier2(cmd, &flushDep);

    r->imgDirtyToKmd = false;
}

static void PublishKmdSurfaceImmediate(EpiVk12Device* d, EpiVk12Resource* r)
{
    if (!d || d->deviceLost || !r || !r->img || (!r->kmdBuf && !r->kmdMap)) return;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkBuffer stagingBuf = VK_NULL_HANDLE;
    VkDeviceMemory stagingMem = VK_NULL_HANDLE;
    uint8_t* stagingMap = nullptr;

    const UINT w = (UINT)(r->desc.Width ? r->desc.Width : 1u);
    const UINT h = r->desc.Height ? r->desc.Height : 1u;
    const uint32_t bpp = r->fmtInfo.blockBytes ? r->fmtInfo.blockBytes : 4u;
    const uint32_t rowBytes = w * bpp;
    const uint32_t pitch = r->kmdPitch ? r->kmdPitch : rowBytes;
    const uint64_t copyBytes = (uint64_t)pitch * h;
    const bool useCpu = (!r->kmdBuf && r->kmdMap && copyBytes > 0u);

    if (useCpu && !CreateVkBufferFor(d, copyBytes, true, true, &stagingBuf, &stagingMem, nullptr, &stagingMap)) {
        return;
    }

    VkCommandPoolCreateInfo cp = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cp.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cp.queueFamilyIndex = d->queueFamily;
    if (d->vk.CreateCommandPool(d->dev, &cp, nullptr, &pool) == VK_SUCCESS) {
        VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (d->vk.AllocateCommandBuffers(d->dev, &ca, &cmd) == VK_SUCCESS &&
            d->vk.CreateFence(d->dev, &fc, nullptr, &fence) == VK_SUCCESS) {
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (d->vk.BeginCommandBuffer(cmd, &bi) == VK_SUCCESS) {
                if (!useCpu) {
                    RecordKmdPublish(d, cmd, r);
                } else {
                    EnsureImageGeneral(d, cmd, r);
                    VkBufferImageCopy reg = {};
                    reg.bufferRowLength = bpp ? (pitch / bpp) : 0u;
                    reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                    reg.imageExtent = { w, h, 1u };
                    d->vk.CmdCopyImageToBuffer(cmd, r->img, VK_IMAGE_LAYOUT_GENERAL, stagingBuf, 1, &reg);
                }
                if (d->vk.EndCommandBuffer(cmd) == VK_SUCCESS) {
                    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &cmd;
                    const VkResult vr = d->vk.QueueSubmit(d->queue, 1, &si, fence);
                    if (vr == VK_SUCCESS) {
                        const VkResult wvr = d->vk.WaitForFences(d->dev, 1, &fence, VK_TRUE, 5000000000ULL);
                        if (wvr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
                        else if (wvr == VK_SUCCESS && useCpu && stagingMap) {
                            if (r->trailer) InterlockedIncrement(&r->trailer->Writer);
                            for (UINT y = 0; y < h; ++y) {
                                memcpy(r->kmdMap + (size_t)y * pitch, stagingMap + (size_t)y * pitch, rowBytes);
                            }
                            if (r->trailer) {
                                MemoryBarrier();
                                r->trailer->Stamp = NextSurfaceStamp();
                                InterlockedIncrement(&r->trailer->Writer);
                            }
                            r->imgDirtyToKmd = false;
                        }
                    } else if (vr == VK_ERROR_DEVICE_LOST) {
                        d->deviceLost = true;
                    }
                }
            }
        }
    }

    if (fence) d->vk.DestroyFence(d->dev, fence, nullptr);
    if (pool) d->vk.DestroyCommandPool(d->dev, pool, nullptr);
    if (stagingBuf) {
        UnregisterBufferVa(d, stagingBuf);
        if (stagingMap && stagingMem) d->vk.UnmapMemory(d->dev, stagingMem);
        d->vk.DestroyBuffer(d->dev, stagingBuf, nullptr);
    }
    if (stagingMem) d->vk.FreeMemory(d->dev, stagingMem, nullptr);
}

// ---- Transient Descriptor Pool Helpers (owned by EpiVk12CommandAllocator) ----

static VkDescriptorPool CreateAllocatorDescPool(EpiVk12Device* d, const EpiVk12RsPlan* plan)
{
    uint32_t req[8] = {};
    if (plan) plan->CalcDescriptorTypeCounts(req);
    auto sz = [&](uint32_t base, uint32_t idx) -> uint32_t {
        const uint32_t need = req[idx] * 4u;
        return need > base ? need : base;
    };
    const VkDescriptorPoolSize sizes[] = {
        { VK_DESCRIPTOR_TYPE_SAMPLER,              sz(512u,  EPI_VK12_VK_DESC_SAMPLER) },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,        sz(2048u, EPI_VK12_VK_DESC_SAMPLED_IMAGE) },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,        sz(1024u, EPI_VK12_VK_DESC_STORAGE_IMAGE) },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, sz(1024u, EPI_VK12_VK_DESC_UNIFORM_TEXEL_BUFFER) },
        { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, sz(1024u, EPI_VK12_VK_DESC_STORAGE_TEXEL_BUFFER) },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,       sz(1024u, EPI_VK12_VK_DESC_UNIFORM_BUFFER) },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,       sz(2048u, EPI_VK12_VK_DESC_STORAGE_BUFFER) },
    };
    VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    ci.maxSets = 256;
    ci.poolSizeCount = (uint32_t)(sizeof(sizes) / sizeof(sizes[0]));
    ci.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (d->vk.CreateDescriptorPool(d->dev, &ci, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    return pool;
}

static VkDescriptorSet AllocDescSetFromAllocator(EpiVk12CommandAllocator* a, const EpiVk12RootSignature* rs)
{
    if (!a || !a->dev || !rs || !rs->setLayout) return VK_NULL_HANDLE;
    EpiVk12Device* d = a->dev;

    for (int attempt = 0; attempt < 4; ++attempt) {
        if (a->activeDescPool >= a->descPools.size()) {
            VkDescriptorPool np = CreateAllocatorDescPool(d, &rs->plan);
            if (!np) return VK_NULL_HANDLE;
            a->descPools.push_back(np);
        }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = a->descPools[a->activeDescPool];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &rs->setLayout;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        const VkResult vr = d->vk.AllocateDescriptorSets(d->dev, &ai, &ds);
        if (vr == VK_SUCCESS) return ds;
        if (vr == VK_ERROR_OUT_OF_POOL_MEMORY || vr == VK_ERROR_FRAGMENTED_POOL) {
            ++a->activeDescPool;
            continue;
        }
        EpiVk12Log("AllocateDescriptorSets -> %d", (int)vr);
        return VK_NULL_HANDLE;
    }
    return VK_NULL_HANDLE;
}

// ---- Command Allocator DDI ----

static SIZE_T APIENTRY Vk12CalcPrivateCommandAllocatorSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATECOMMANDALLOCATOR*)
{
    return sizeof(EpiVk12CommandAllocator);
}

static HRESULT APIENTRY Vk12CreateCommandAllocator(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATECOMMANDALLOCATOR* p)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !p || !p->hDrvCommandAllocator.pDrvPrivate) return E_INVALIDARG;
    auto* a = new (p->hDrvCommandAllocator.pDrvPrivate) EpiVk12CommandAllocator();
    a->dev = d;
    a->type = p->Type;
    a->queueFlags = p->QueueFlags;

    VkCommandPoolCreateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = d->queueFamily;
    const VkResult vr = d->vk.CreateCommandPool(d->dev, &ci, nullptr, &a->pool);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateCommandPool -> %d", (int)vr);
        a->~EpiVk12CommandAllocator();
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

static void APIENTRY Vk12DestroyCommandAllocator(D3D12DDI_HDEVICE hDev, D3D12DDI_HCOMMANDALLOCATOR hAlloc)
{
    EpiVk12Device* d = Dev(hDev);
    auto* a = static_cast<EpiVk12CommandAllocator*>(hAlloc.pDrvPrivate);
    if (!a) return;
    if (d) {
        for (VkDescriptorPool dp : a->descPools) {
            if (dp) d->vk.DestroyDescriptorPool(d->dev, dp, nullptr);
        }
        a->descPools.clear();
        if (a->pool) {
            if (!a->buffers.empty()) {
                d->vk.FreeCommandBuffers(d->dev, a->pool, (uint32_t)a->buffers.size(), a->buffers.data());
            }
            d->vk.DestroyCommandPool(d->dev, a->pool, nullptr);
        }
    }
    a->~EpiVk12CommandAllocator();
}

static void APIENTRY Vk12ResetCommandAllocator(D3D12DDI_HCOMMANDALLOCATOR hAlloc)
{
    auto* a = static_cast<EpiVk12CommandAllocator*>(hAlloc.pDrvPrivate);
    if (!a || !a->dev) return;
    if (a->pool) (void)a->dev->vk.ResetCommandPool(a->dev->dev, a->pool, 0);
    a->nextBuf = 0;
    for (VkDescriptorPool dp : a->descPools) {
        if (dp) (void)a->dev->vk.ResetDescriptorPool(a->dev->dev, dp, 0);
    }
    a->activeDescPool = 0;
}

static VkCommandBuffer AcquireAllocatorCmdBuf(EpiVk12CommandAllocator* a)
{
    if (!a || !a->dev || !a->pool) return VK_NULL_HANDLE;
    if (a->nextBuf < a->buffers.size()) {
        VkCommandBuffer cb = a->buffers[a->nextBuf++];
        (void)a->dev->vk.ResetCommandBuffer(cb, 0);
        return cb;
    }
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = a->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (a->dev->vk.AllocateCommandBuffers(a->dev->dev, &ai, &cb) != VK_SUCCESS) return VK_NULL_HANDLE;
    a->buffers.push_back(cb);
    a->nextBuf = (uint32_t)a->buffers.size();
    return cb;
}

// ---- Command List DDI ----

static SIZE_T APIENTRY Vk12CalcPrivateCommandListSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_LIST_0001*)
{
    return sizeof(EpiVk12CommandList);
}

static bool BeginCmdListRecording(EpiVk12CommandList* cl, EpiVk12CommandAllocator* alloc)
{
    cl->alloc = alloc;
    cl->cmd = AcquireAllocatorCmdBuf(alloc);
    cl->recording = false;
    cl->closed = false;
    cl->renderingActive = false;
    cl->numRtvs = 0;
    cl->hasDsv = false;
    cl->numViewports = 0;
    cl->numScissors = 0;
    cl->blendFactor[0] = cl->blendFactor[1] = cl->blendFactor[2] = cl->blendFactor[3] = 1.0f;
    cl->stencilRef = 0;
    cl->topology = D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    memset(cl->vbs, 0, sizeof(cl->vbs));
    cl->maxVbSlot = 0;
    cl->vbsDirty = false;
    cl->ib = {};
    cl->hasIb = false;
    cl->ibDirty = false;
    cl->numBoundHeaps = 0;
    cl->curPso = nullptr;
    cl->boundGfxPso = nullptr;
    cl->boundCmpPso = nullptr;
    cl->gfxRoot.Reset();
    cl->cmpRoot.Reset();
    cl->activeOccHeap = nullptr;
    cl->activeOccIndex = 0;
    cl->activeOccBinary = false;
    cl->activeOccStartedInVk = false;
    cl->activeOccCompletedAny = false;
    cl->kmdDirtyOnSubmit.clear();
    if (!cl->cmd) return false;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (cl->dev->vk.BeginCommandBuffer(cl->cmd, &bi) != VK_SUCCESS) return false;
    cl->recording = true;
    return true;
}

static HRESULT APIENTRY Vk12CreateCommandList(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_COMMAND_LIST_0001* p)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !p || !p->hDrvCommandList.pDrvPrivate) return E_INVALIDARG;
    auto* cl = new (p->hDrvCommandList.pDrvPrivate) EpiVk12CommandList();
    cl->dev = d;
    cl->hRt = p->hRTCommandList;
    cl->type = p->Type;
    cl->queueFlags = p->QueueFlags;

    if (d->um22 && d->um22->pfnSetCommandListDDITableCb && d->adapter && d->adapter->hCmdList3DTable.handle) {
        d->um22->pfnSetCommandListDDITableCb(p->hRTCommandList, d->adapter->hCmdList3DTable);
    }

    auto* alloc = static_cast<EpiVk12CommandAllocator*>(p->hDrvCommandAllocator.pDrvPrivate);
    if (alloc) {
        if (!BeginCmdListRecording(cl, alloc)) {
            cl->~EpiVk12CommandList();
            return E_OUTOFMEMORY;
        }
    }
    return S_OK;
}

static void APIENTRY Vk12DestroyCommandList(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDLIST hCl)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) cl->~EpiVk12CommandList();
}

static void APIENTRY Vk12CloseCommandList(D3D12DDI_HCOMMANDLIST hCl)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || cl->closed) return;
    EndRenderingIfActive(cl);
    for (EpiVk12Resource* r : cl->kmdDirtyOnSubmit) {
        if (r && r->imgDirtyToKmd && r->kmdBuf) RecordKmdPublish(cl->dev, cl->cmd, r);
    }
    cl->kmdDirtyOnSubmit.clear();
    const VkResult vr = cl->dev->vk.EndCommandBuffer(cl->cmd);
    cl->recording = false;
    cl->closed = (vr == VK_SUCCESS);
    if (vr != VK_SUCCESS && cl->dev->um22 && cl->dev->um22->pfnSetCommandListErrorCb) {
        cl->dev->um22->pfnSetCommandListErrorCb(cl->hRt, E_FAIL);
    }
}

static void APIENTRY Vk12ResetCommandList(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDIARG_RESETCOMMANDLIST* p)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !p) return;
    auto* alloc = static_cast<EpiVk12CommandAllocator*>(p->hDrvCommandAllocator.pDrvPrivate);
    if (!BeginCmdListRecording(cl, alloc) && cl->dev->um22 && cl->dev->um22->pfnSetCommandListErrorCb) {
        cl->dev->um22->pfnSetCommandListErrorCb(cl->hRt, E_OUTOFMEMORY);
    }
}

// ---- Command List Recording: Barriers, Clears, Copies ----

static void APIENTRY Vk12ResourceBarrier(
    D3D12DDI_HCOMMANDLIST hCl, UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022* pBarriers)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !cl->recording || !count || !pBarriers) return;
    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;

    std::vector<VkImageMemoryBarrier2> imgBarriers;
    std::vector<VkBufferMemoryBarrier2> bufBarriers;
    std::vector<VkMemoryBarrier2> memBarriers;
    imgBarriers.reserve(count);

    for (UINT i = 0; i < count; ++i) {
        const auto& b = pBarriers[i];
        if (b.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION) {
            if (b.Flags & D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) continue;
            auto* r = static_cast<EpiVk12Resource*>(b.Transition.hResource.pDrvPrivate);
            if (!r) continue;
            const EpiVk12Sync2State src = EpiVk12StateToSync2((uint32_t)b.Transition.StateBefore);
            const EpiVk12Sync2State dst = EpiVk12StateToSync2((uint32_t)b.Transition.StateAfter);
            if (r->img) {
                VkImageMemoryBarrier2 ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
                ib.srcStageMask = r->imgInitialized ? src.stageMask : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
                ib.srcAccessMask = r->imgInitialized ? src.accessMask : 0u;
                ib.dstStageMask = dst.stageMask;
                ib.dstAccessMask = dst.accessMask;
                ib.oldLayout = r->imgInitialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
                ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                ib.image = r->img;
                ib.subresourceRange = { r->fmtInfo.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
                imgBarriers.push_back(ib);
                r->imgInitialized = true;
            } else if (r->buf) {
                VkBufferMemoryBarrier2 bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2 };
                bb.srcStageMask = src.stageMask;
                bb.srcAccessMask = src.accessMask;
                bb.dstStageMask = dst.stageMask;
                bb.dstAccessMask = dst.accessMask;
                bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                bb.buffer = r->buf;
                bb.offset = 0;
                bb.size = VK_WHOLE_SIZE;
                bufBarriers.push_back(bb);
            }
        } else {
            VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            memBarriers.push_back(mb);
        }
    }

    if (!imgBarriers.empty() || !bufBarriers.empty() || !memBarriers.empty()) {
        VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        dep.memoryBarrierCount = (uint32_t)memBarriers.size();
        dep.pMemoryBarriers = memBarriers.empty() ? nullptr : memBarriers.data();
        dep.bufferMemoryBarrierCount = (uint32_t)bufBarriers.size();
        dep.pBufferMemoryBarriers = bufBarriers.empty() ? nullptr : bufBarriers.data();
        dep.imageMemoryBarrierCount = (uint32_t)imgBarriers.size();
        dep.pImageMemoryBarriers = imgBarriers.empty() ? nullptr : imgBarriers.data();
        d->vk.CmdPipelineBarrier2(cl->cmd, &dep);
        InterlockedIncrement(&d->cntBarriers);
    }
}

static void APIENTRY Vk12ClearRenderTargetView(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE viewHandle,
    const FLOAT color[4],
    UINT numRects,
    const D3D12DDI_RECT* pRects)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    const auto* desc = reinterpret_cast<const EpiVk12Descriptor*>(viewHandle.ptr);
    if (!cl || !cl->recording || !desc || desc->kind != EpiVk12DescKind::Rtv || !desc->res || !desc->res->img) return;
    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;
    EpiVk12Resource* r = desc->res;
    EnsureImageGeneral(d, cl->cmd, r);

    VkClearColorValue cv = {};
    memcpy(cv.float32, color, sizeof(cv.float32));

    if (numRects == 0 || !pRects || !desc->imgView) {
        VkImageSubresourceRange range = {
            VK_IMAGE_ASPECT_COLOR_BIT, desc->sizeOrMip, 1u, desc->firstLayer, desc->layerCount ? desc->layerCount : 1u
        };
        d->vk.CmdClearColorImage(cl->cmd, r->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
    } else {
        const uint32_t mw = EpiVk12MipDim((uint32_t)r->desc.Width, desc->sizeOrMip);
        const uint32_t mh = EpiVk12MipDim(r->desc.Height, desc->sizeOrMip);
        VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        att.imageView = desc->imgView;
        att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { mw, mh } };
        ri.layerCount = desc->layerCount ? desc->layerCount : 1u;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;

        d->vk.CmdBeginRendering(cl->cmd, &ri);
        VkClearAttachment ca = {};
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ca.colorAttachment = 0;
        ca.clearValue.color = cv;
        for (UINT i = 0; i < numRects; ++i) {
            if (pRects[i].right <= pRects[i].left || pRects[i].bottom <= pRects[i].top) continue;
            VkClearRect cr = {};
            cr.rect.offset = { pRects[i].left, pRects[i].top };
            cr.rect.extent = { (uint32_t)(pRects[i].right - pRects[i].left), (uint32_t)(pRects[i].bottom - pRects[i].top) };
            cr.baseArrayLayer = 0;
            cr.layerCount = ri.layerCount;
            d->vk.CmdClearAttachments(cl->cmd, 1, &ca, 1, &cr);
        }
        d->vk.CmdEndRendering(cl->cmd);
    }

    // Ensure clear writes are visible to subsequent graphics rendering on this RT.
    VkImageMemoryBarrier2 postClear = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    postClear.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    postClear.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    postClear.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    postClear.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
    postClear.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    postClear.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    postClear.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    postClear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    postClear.image = r->img;
    postClear.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, desc->sizeOrMip, 1u, desc->firstLayer, desc->layerCount ? desc->layerCount : 1u };
    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &postClear;
    d->vk.CmdPipelineBarrier2(cl->cmd, &dep);

    if (r->hAlloc) {
        r->imgDirtyToKmd = true;
        cl->kmdDirtyOnSubmit.push_back(r);
    }
    InterlockedIncrement(&d->cntClears);
}

static void APIENTRY Vk12ClearDepthStencilView(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE viewHandle,
    UINT clearFlags,
    FLOAT depth,
    UINT8 stencil,
    UINT numRects,
    const D3D12DDI_RECT* pRects)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    const auto* desc = reinterpret_cast<const EpiVk12Descriptor*>(viewHandle.ptr);
    if (!cl || !cl->recording || !desc || desc->kind != EpiVk12DescKind::Dsv || !desc->res || !desc->res->img) return;
    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;
    EpiVk12Resource* r = desc->res;
    EnsureImageGeneral(d, cl->cmd, r);

    VkImageAspectFlags aspect = 0;
    if ((clearFlags & 0x1u) && r->fmtInfo.isDepth) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((clearFlags & 0x2u) && r->fmtInfo.isStencil) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!aspect) return;

    VkClearDepthStencilValue cv = { depth, stencil };
    if (numRects == 0 || !pRects || !desc->imgView) {
        VkImageSubresourceRange range = {
            aspect, desc->sizeOrMip, 1u, desc->firstLayer, desc->layerCount ? desc->layerCount : 1u
        };
        d->vk.CmdClearDepthStencilImage(cl->cmd, r->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
    } else {
        const uint32_t mw = EpiVk12MipDim((uint32_t)r->desc.Width, desc->sizeOrMip);
        const uint32_t mh = EpiVk12MipDim(r->desc.Height, desc->sizeOrMip);
        VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        att.imageView = desc->imgView;
        att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { mw, mh } };
        ri.layerCount = desc->layerCount ? desc->layerCount : 1u;
        if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ri.pDepthAttachment = &att;
        if (aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ri.pStencilAttachment = &att;

        d->vk.CmdBeginRendering(cl->cmd, &ri);
        VkClearAttachment ca = {};
        ca.aspectMask = aspect;
        ca.clearValue.depthStencil = cv;
        for (UINT i = 0; i < numRects; ++i) {
            if (pRects[i].right <= pRects[i].left || pRects[i].bottom <= pRects[i].top) continue;
            VkClearRect cr = {};
            cr.rect.offset = { pRects[i].left, pRects[i].top };
            cr.rect.extent = { (uint32_t)(pRects[i].right - pRects[i].left), (uint32_t)(pRects[i].bottom - pRects[i].top) };
            cr.baseArrayLayer = 0;
            cr.layerCount = ri.layerCount;
            d->vk.CmdClearAttachments(cl->cmd, 1, &ca, 1, &cr);
        }
        d->vk.CmdEndRendering(cl->cmd);
    }

    VkImageMemoryBarrier2 postClear = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    postClear.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    postClear.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    postClear.dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    postClear.dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    postClear.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    postClear.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    postClear.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    postClear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    postClear.image = r->img;
    postClear.subresourceRange = { aspect, desc->sizeOrMip, 1u, desc->firstLayer, desc->layerCount ? desc->layerCount : 1u };
    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &postClear;
    d->vk.CmdPipelineBarrier2(cl->cmd, &dep);

    InterlockedIncrement(&d->cntClears);
}

static void APIENTRY Vk12CopyBufferRegion(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDIARG_BUFFER_PLACEMENT dst,
    D3D12DDIARG_BUFFER_PLACEMENT src,
    UINT64 numBytes)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !cl->recording || !numBytes) return;
    EndRenderingIfActive(cl);
    auto* dr = static_cast<EpiVk12Resource*>(dst.BaseAddress.UMD.hResource.pDrvPrivate);
    auto* sr = static_cast<EpiVk12Resource*>(src.BaseAddress.UMD.hResource.pDrvPrivate);
    if (!dr || !sr || !dr->buf || !sr->buf) return;

    VkBufferCopy reg = { src.BaseAddress.UMD.Offset, dst.BaseAddress.UMD.Offset, numBytes };
    cl->dev->vk.CmdCopyBuffer(cl->cmd, sr->buf, dr->buf, 1, &reg);
    InterlockedIncrement(&cl->dev->cntCopies);
}

static void APIENTRY Vk12CopyTextureRegion(
    D3D12DDI_HCOMMANDLIST hCl,
    const D3D12DDIARG_BUFFER_PLACEMENT* pDst,
    D3D12DDIARG_PLACED_RESOURCE dstPlaced,
    UINT dstX, UINT dstY, UINT dstZ,
    const D3D12DDIARG_BUFFER_PLACEMENT* pSrc,
    D3D12DDIARG_PLACED_RESOURCE srcPlaced,
    const D3D12DDI_BOX* pSrcBox)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !cl->recording || !pDst || !pSrc) return;
    EndRenderingIfActive(cl);
    auto* dr = static_cast<EpiVk12Resource*>(pDst->BaseAddress.UMD.hResource.pDrvPrivate);
    auto* sr = static_cast<EpiVk12Resource*>(pSrc->BaseAddress.UMD.hResource.pDrvPrivate);
    if (!dr || !sr) return;
    EpiVk12Device* d = cl->dev;

    auto extractPitched = [](const D3D12DDIARG_PLACED_RESOURCE& pr, DXGI_FORMAT* fmt, UINT* w, UINT* h, UINT* dp, UINT* pitch) {
        if (pr.Layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED && pr.pLayout) {
            const auto* l = static_cast<const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT*>(pr.pLayout);
            *fmt = l->Format; *w = l->VirtualWidth; *h = l->VirtualHeight; *dp = l->VirtualDepth; *pitch = l->Pitch;
            return true;
        }
        if (pr.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED && pr.pLayout) {
            const auto* l = static_cast<const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT*>(pr.pLayout);
            const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)l->Format);
            *fmt = l->Format; *w = l->PhysicalWidth * fi.blockW; *h = l->PhysicalHeight * fi.blockH; *dp = l->PhysicalDepth; *pitch = l->Pitch;
            return true;
        }
        return false;
    };

    if (sr->buf && dr->img) {
        EnsureImageGeneral(d, cl->cmd, dr);
        DXGI_FORMAT pfmt = dr->desc.Format;
        UINT pw = (UINT)dr->desc.Width, ph = dr->desc.Height, pd = 1u, pitch = 0u;
        extractPitched(srcPlaced, &pfmt, &pw, &ph, &pd, &pitch);
        const UINT sub = (UINT)pDst->BaseAddress.UMD.Offset;
        const UINT mips = dr->desc.MipLevels ? dr->desc.MipLevels : 1u;
        const UINT mip = sub % mips, layer = sub / mips;
        const EpiVk12FormatInfo fi = dr->fmtInfo;
        const UINT bw = pSrcBox ? (UINT)(pSrcBox->Right - pSrcBox->Left) : pw;
        const UINT bh = pSrcBox ? (UINT)(pSrcBox->Bottom - pSrcBox->Top) : ph;
        const UINT bd = pSrcBox ? (UINT)(pSrcBox->Back - pSrcBox->Front) : pd;

        VkBufferImageCopy reg = {};
        reg.bufferOffset = pSrc->BaseAddress.UMD.Offset;
        reg.bufferRowLength = (pitch && fi.blockBytes) ? (pitch / fi.blockBytes * fi.blockW) : 0u;
        reg.imageSubresource = { static_cast<VkImageAspectFlags>((fi.aspect & EPI_VK12_ASPECT_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), mip, layer, 1u };
        reg.imageOffset = { (int32_t)dstX, (int32_t)dstY, (int32_t)dstZ };
        reg.imageExtent = { bw ? bw : 1u, bh ? bh : 1u, bd ? bd : 1u };
        d->vk.CmdCopyBufferToImage(cl->cmd, sr->buf, dr->img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        if (dr->hAlloc) { dr->imgDirtyToKmd = true; cl->kmdDirtyOnSubmit.push_back(dr); }
    } else if (sr->img && dr->buf) {
        EnsureImageGeneral(d, cl->cmd, sr);
        DXGI_FORMAT pfmt = sr->desc.Format;
        UINT pw = (UINT)sr->desc.Width, ph = sr->desc.Height, pd = 1u, pitch = 0u;
        extractPitched(dstPlaced, &pfmt, &pw, &ph, &pd, &pitch);
        const UINT sub = (UINT)pSrc->BaseAddress.UMD.Offset;
        const UINT mips = sr->desc.MipLevels ? sr->desc.MipLevels : 1u;
        const UINT mip = sub % mips, layer = sub / mips;
        const EpiVk12FormatInfo fi = sr->fmtInfo;
        const UINT bw = pSrcBox ? (UINT)(pSrcBox->Right - pSrcBox->Left) : EpiVk12MipDim((UINT)sr->desc.Width, mip);
        const UINT bh = pSrcBox ? (UINT)(pSrcBox->Bottom - pSrcBox->Top) : EpiVk12MipDim(sr->desc.Height, mip);
        const UINT bd = pSrcBox ? (UINT)(pSrcBox->Back - pSrcBox->Front) : 1u;

        VkBufferImageCopy reg = {};
        reg.bufferOffset = pDst->BaseAddress.UMD.Offset;
        reg.bufferRowLength = (pitch && fi.blockBytes) ? (pitch / fi.blockBytes * fi.blockW) : 0u;
        reg.imageSubresource = { static_cast<VkImageAspectFlags>((fi.aspect & EPI_VK12_ASPECT_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), mip, layer, 1u };
        reg.imageOffset = pSrcBox ? VkOffset3D{ (int32_t)pSrcBox->Left, (int32_t)pSrcBox->Top, (int32_t)pSrcBox->Front } : VkOffset3D{ 0, 0, 0 };
        reg.imageExtent = { bw ? bw : 1u, bh ? bh : 1u, bd ? bd : 1u };
        d->vk.CmdCopyImageToBuffer(cl->cmd, sr->img, VK_IMAGE_LAYOUT_GENERAL, dr->buf, 1, &reg);
    } else if (sr->img && dr->img) {
        EnsureImageGeneral(d, cl->cmd, sr);
        EnsureImageGeneral(d, cl->cmd, dr);
        const UINT ssub = (UINT)pSrc->BaseAddress.UMD.Offset;
        const UINT dsub = (UINT)pDst->BaseAddress.UMD.Offset;
        const UINT smips = sr->desc.MipLevels ? sr->desc.MipLevels : 1u;
        const UINT dmips = dr->desc.MipLevels ? dr->desc.MipLevels : 1u;
        const UINT smip = ssub % smips, slayer = ssub / smips;
        const UINT dmip = dsub % dmips, dlayer = dsub / dmips;
        const UINT bw = pSrcBox ? (UINT)(pSrcBox->Right - pSrcBox->Left) : EpiVk12MipDim((UINT)sr->desc.Width, smip);
        const UINT bh = pSrcBox ? (UINT)(pSrcBox->Bottom - pSrcBox->Top) : EpiVk12MipDim(sr->desc.Height, smip);
        const UINT bd = pSrcBox ? (UINT)(pSrcBox->Back - pSrcBox->Front) : 1u;

        VkImageCopy reg = {};
        reg.srcSubresource = { sr->fmtInfo.aspect, smip, slayer, 1u };
        reg.srcOffset = pSrcBox ? VkOffset3D{ (int32_t)pSrcBox->Left, (int32_t)pSrcBox->Top, (int32_t)pSrcBox->Front } : VkOffset3D{ 0, 0, 0 };
        reg.dstSubresource = { dr->fmtInfo.aspect, dmip, dlayer, 1u };
        reg.dstOffset = { (int32_t)dstX, (int32_t)dstY, (int32_t)dstZ };
        reg.extent = { bw ? bw : 1u, bh ? bh : 1u, bd ? bd : 1u };
        d->vk.CmdCopyImage(cl->cmd, sr->img, VK_IMAGE_LAYOUT_GENERAL, dr->img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        if (dr->hAlloc) { dr->imgDirtyToKmd = true; cl->kmdDirtyOnSubmit.push_back(dr); }
    }
    InterlockedIncrement(&d->cntCopies);
}

static void APIENTRY Vk12ResourceCopy(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HRESOURCE hDst, D3D12DDI_HRESOURCE hSrc)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* dr = static_cast<EpiVk12Resource*>(hDst.pDrvPrivate);
    auto* sr = static_cast<EpiVk12Resource*>(hSrc.pDrvPrivate);
    if (!cl || !cl->recording || !dr || !sr) return;
    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;

    if (dr->buf && sr->buf) {
        const uint64_t bytes = dr->desc.Width < sr->desc.Width ? dr->desc.Width : sr->desc.Width;
        if (bytes) {
            VkBufferCopy reg = { 0, 0, bytes };
            d->vk.CmdCopyBuffer(cl->cmd, sr->buf, dr->buf, 1, &reg);
        }
    } else if (dr->img && sr->img) {
        EnsureImageGeneral(d, cl->cmd, sr);
        EnsureImageGeneral(d, cl->cmd, dr);
        const UINT mips = (sr->desc.MipLevels < dr->desc.MipLevels ? sr->desc.MipLevels : dr->desc.MipLevels);
        const UINT layers = (sr->desc.ResourceType == D3D12DDI_RT_TEXTURE3D) ? 1u
                          : (sr->desc.DepthOrArraySize < dr->desc.DepthOrArraySize ? sr->desc.DepthOrArraySize : dr->desc.DepthOrArraySize);
        for (UINT m = 0; m < (mips ? mips : 1u); ++m) {
            VkImageCopy reg = {};
            reg.srcSubresource = { sr->fmtInfo.aspect, m, 0, layers ? layers : 1u };
            reg.dstSubresource = { dr->fmtInfo.aspect, m, 0, layers ? layers : 1u };
            reg.extent = {
                EpiVk12MipDim((UINT)sr->desc.Width, m),
                EpiVk12MipDim(sr->desc.Height, m),
                (sr->desc.ResourceType == D3D12DDI_RT_TEXTURE3D) ? EpiVk12MipDim(sr->desc.DepthOrArraySize, m) : 1u
            };
            d->vk.CmdCopyImage(cl->cmd, sr->img, VK_IMAGE_LAYOUT_GENERAL, dr->img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        }
        if (dr->hAlloc) { dr->imgDirtyToKmd = true; cl->kmdDirtyOnSubmit.push_back(dr); }
    }
    InterlockedIncrement(&d->cntCopies);
}

static void APIENTRY Vk12CopyTiles(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_HRESOURCE hResource,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* pRegionStartCoord,
    const D3D12DDI_TILE_REGION_SIZE* pRegionSize,
    D3D12DDI_HRESOURCE hBuffer,
    UINT64 bufferStartOffsetInBytes,
    D3D12DDI_TILE_COPY_FLAGS flags)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* tr = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    auto* br = static_cast<EpiVk12Resource*>(hBuffer.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !tr || !br || !br->buf) return;
    const bool bufToTile = (flags & D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE) != 0;
    const bool tileToBuf = (flags & D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER) != 0;
    if (!bufToTile && !tileToBuf) return;

    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;
    const EpiVk12TileCoord start = pRegionStartCoord
        ? EpiVk12TileCoord{ pRegionStartCoord->X, pRegionStartCoord->Y, pRegionStartCoord->Z, pRegionStartCoord->Subresource }
        : EpiVk12TileCoord{};
    EpiVk12TileRegion reg = {};
    const EpiVk12TileRegion* pReg = nullptr;
    if (pRegionSize) {
        reg.numTiles = pRegionSize->NumTiles;
        reg.useBox = (pRegionSize->UseBox != FALSE);
        reg.width = pRegionSize->Width;
        reg.height = pRegionSize->Height;
        reg.depth = pRegionSize->Depth;
        pReg = &reg;
    }

    const EpiVk12TiledResourceLayout& lay = tr->isReserved
        ? tr->tiledLayout
        : (tr->isBuffer
               ? EpiVk12BuildTiledBufferLayout(tr->desc.Width)
               : EpiVk12BuildTiledTexture2DLayout(
                     (uint32_t)(tr->desc.Width ? tr->desc.Width : 1u),
                     tr->desc.Height ? tr->desc.Height : 1u,
                     tr->desc.MipLevels ? tr->desc.MipLevels : 1u,
                     tr->desc.DepthOrArraySize ? tr->desc.DepthOrArraySize : 1u,
                     (uint32_t)tr->desc.Format,
                     tr->desc.SampleDesc.Count ? tr->desc.SampleDesc.Count : 1u));

    std::vector<epi_tile_detail::TileLoc> tiles;
    epi_tile_detail::ExpandRegionTiles(lay, start, pReg, true, tiles);
    if (tiles.empty()) return;

    uint64_t linOff = bufferStartOffsetInBytes;
    if (tr->buf) {
        for (const auto& tl : tiles) {
            if (linOff + EPI_VK12_TILE_BYTES > br->desc.Width) break;
            VkBufferCopy bc = {};
            bc.size = EPI_VK12_TILE_BYTES;
            if (bufToTile) {
                bc.srcOffset = linOff;
                bc.dstOffset = tl.resourceOffset;
                d->vk.CmdCopyBuffer(cl->cmd, br->buf, tr->buf, 1, &bc);
            } else {
                bc.srcOffset = tl.resourceOffset;
                bc.dstOffset = linOff;
                d->vk.CmdCopyBuffer(cl->cmd, tr->buf, br->buf, 1, &bc);
            }
            linOff += EPI_VK12_TILE_BYTES;
        }
    } else if (tr->img) {
        EnsureImageGeneral(d, cl->cmd, tr);
        const VkImageAspectFlags asp = static_cast<VkImageAspectFlags>(
            (tr->fmtInfo.aspect & EPI_VK12_ASPECT_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        for (const auto& tl : tiles) {
            if (!tl.isImageTile) {
                linOff += EPI_VK12_TILE_BYTES;
                continue;
            }
            if (linOff + EPI_VK12_TILE_BYTES > br->desc.Width) break;
            const uint32_t mw = EpiVk12MipDim(lay.width, tl.mipLevel);
            const uint32_t mh = EpiVk12MipDim(lay.height, tl.mipLevel);
            const uint32_t ox = tl.tileX * lay.tileShape.widthInTexels;
            const uint32_t oy = tl.tileY * lay.tileShape.heightInTexels;
            const uint32_t ex = (ox + lay.tileShape.widthInTexels <= mw) ? lay.tileShape.widthInTexels : (mw - ox);
            const uint32_t ey = (oy + lay.tileShape.heightInTexels <= mh) ? lay.tileShape.heightInTexels : (mh - oy);
            VkBufferImageCopy bic = {};
            bic.bufferOffset = linOff;
            bic.bufferRowLength = lay.tileShape.widthInTexels;
            bic.bufferImageHeight = lay.tileShape.heightInTexels;
            bic.imageSubresource = { asp, tl.mipLevel, tl.arrayLayer, 1u };
            bic.imageOffset = { (int32_t)ox, (int32_t)oy, 0 };
            bic.imageExtent = { ex ? ex : 1u, ey ? ey : 1u, 1u };
            if (bufToTile) {
                d->vk.CmdCopyBufferToImage(cl->cmd, br->buf, tr->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
            } else {
                d->vk.CmdCopyImageToBuffer(cl->cmd, tr->img, VK_IMAGE_LAYOUT_GENERAL, br->buf, 1, &bic);
            }
            linOff += EPI_VK12_TILE_BYTES;
        }
    }
    InterlockedIncrement(&d->cntCopies);
}

// ---- Pipeline / IA / RS / OM / Descriptor / Root Argument State ----

static void APIENTRY Vk12OMSetRenderTargets(
    D3D12DDI_HCOMMANDLIST hCl,
    UINT numRtvs,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE* pRtvs,
    BOOL singleHandle,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE* pDsv)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    EndRenderingIfActive(cl);
    cl->numRtvs = numRtvs > 8u ? 8u : numRtvs;
    for (UINT i = 0; i < cl->numRtvs; ++i) {
        if (singleHandle && pRtvs) cl->rtvs[i].ptr = pRtvs[0].ptr + (SIZE_T)i * EPI_VK12_DESCRIPTOR_STRIDE;
        else if (pRtvs) cl->rtvs[i] = pRtvs[i];
        else cl->rtvs[i].ptr = 0;
    }
    cl->hasDsv = (pDsv != nullptr && pDsv->ptr != 0);
    if (cl->hasDsv) cl->dsv = *pDsv;
}

static void APIENTRY Vk12RSSetViewports(D3D12DDI_HCOMMANDLIST hCl, UINT count, const D3D12DDI_VIEWPORT* pVps)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    cl->numViewports = count > 16u ? 16u : count;
    if (pVps && cl->numViewports) memcpy(cl->viewports, pVps, cl->numViewports * sizeof(D3D12DDI_VIEWPORT));
}

static void APIENTRY Vk12RSSetScissorRects(D3D12DDI_HCOMMANDLIST hCl, UINT count, const D3D12DDI_RECT* pRects)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    cl->numScissors = count > 16u ? 16u : count;
    if (pRects && cl->numScissors) memcpy(cl->scissors, pRects, cl->numScissors * sizeof(D3D12DDI_RECT));
}

static void APIENTRY Vk12OMSetBlendFactor(D3D12DDI_HCOMMANDLIST hCl, const FLOAT factor[4])
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl && factor) memcpy(cl->blendFactor, factor, sizeof(cl->blendFactor));
}

static void APIENTRY Vk12OMSetStencilRef(D3D12DDI_HCOMMANDLIST hCl, UINT ref)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) cl->stencilRef = ref;
}

static void APIENTRY Vk12IASetTopology(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_PRIMITIVE_TOPOLOGY topo)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) cl->topology = topo;
}

static void APIENTRY Vk12IASetVertexBuffers(
    D3D12DDI_HCOMMANDLIST hCl, UINT startSlot, UINT numViews, const D3D12DDI_VERTEX_BUFFER_VIEW* pViews)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || startSlot >= 32u) return;
    const UINT count = (startSlot + numViews > 32u) ? (32u - startSlot) : numViews;
    for (UINT i = 0; i < count; ++i) {
        if (pViews) cl->vbs[startSlot + i] = pViews[i];
        else cl->vbs[startSlot + i] = {};
    }
    if (startSlot + count > cl->maxVbSlot) cl->maxVbSlot = startSlot + count;
    cl->vbsDirty = true;
}

static void APIENTRY Vk12IASetIndexBuffer(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDI_INDEX_BUFFER_VIEW* pDesc)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    if (pDesc && pDesc->BufferLocation) {
        cl->ib = *pDesc;
        cl->hasIb = true;
    } else {
        cl->ib = {};
        cl->hasIb = false;
    }
    cl->ibDirty = true;
}

static void APIENTRY Vk12SetDescriptorHeaps(D3D12DDI_HCOMMANDLIST hCl, UINT count, D3D12DDI_HDESCRIPTORHEAP* pHeaps)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    cl->numBoundHeaps = count > 2u ? 2u : count;
    for (UINT i = 0; i < cl->numBoundHeaps; ++i) {
        cl->boundHeaps[i] = static_cast<EpiVk12DescriptorHeap*>(pHeaps[i].pDrvPrivate);
    }
    cl->gfxRoot.descDirty = true;
    cl->cmpRoot.descDirty = true;
}

static void APIENTRY Vk12SetPipelineState(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HPIPELINESTATE hPso)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    cl->curPso = static_cast<EpiVk12PipelineState*>(hPso.pDrvPrivate);
}

static void APIENTRY Vk12SetGraphicsRootSignature(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HROOTSIGNATURE hRs)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    auto* rs = static_cast<EpiVk12RootSignature*>(hRs.pDrvPrivate);
    if (cl->gfxRoot.rootSig != rs) {
        cl->gfxRoot.Reset();
        cl->gfxRoot.rootSig = rs;
    }
}

static void APIENTRY Vk12SetComputeRootSignature(D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HROOTSIGNATURE hRs)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    auto* rs = static_cast<EpiVk12RootSignature*>(hRs.pDrvPrivate);
    if (cl->cmpRoot.rootSig != rs) {
        cl->cmpRoot.Reset();
        cl->cmpRoot.rootSig = rs;
    }
}

static void SetRoot32BitConstantsImpl(
    EpiVk12RootArgState& state, UINT paramIdx, UINT count, const void* pSrc, UINT destOffset)
{
    if (!pSrc || !count || !state.rootSig || paramIdx >= state.rootSig->plan.params.size()) return;
    const auto& pp = state.rootSig->plan.params[paramIdx];
    if (pp.type != EpiVk12RsParamType::Constants) return;
    const uint32_t baseWord = pp.pushWordOffset + destOffset;
    const auto* srcWords = static_cast<const uint32_t*>(pSrc);
    for (UINT i = 0; i < count; ++i) {
        if (destOffset + i >= pp.pushWordCount) break;
        if (baseWord + i >= EpiVk12RootArgState::MAX_PUSH_WORDS) break;
        state.pushWords[baseWord + i] = srcWords[i];
    }
    state.pushDirty = true;
}

static void APIENTRY Vk12SetGraphicsRoot32BitConstant(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT val, UINT off)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) SetRoot32BitConstantsImpl(cl->gfxRoot, idx, 1u, &val, off);
}

static void APIENTRY Vk12SetComputeRoot32BitConstant(D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT val, UINT off)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) SetRoot32BitConstantsImpl(cl->cmpRoot, idx, 1u, &val, off);
}

static void APIENTRY Vk12SetGraphicsRoot32BitConstants(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT count, const void* pSrc, UINT off)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) SetRoot32BitConstantsImpl(cl->gfxRoot, idx, count, pSrc, off);
}

static void APIENTRY Vk12SetComputeRoot32BitConstants(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, UINT count, const void* pSrc, UINT off)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (cl) SetRoot32BitConstantsImpl(cl->cmpRoot, idx, count, pSrc, off);
}

static void APIENTRY Vk12SetGraphicsRootDescriptorTable(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE h)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || idx >= EpiVk12RootArgState::MAX_PARAMS) return;
    cl->gfxRoot.tableGpuHandles[idx] = h.ptr;
    cl->gfxRoot.descDirty = true;
}

static void APIENTRY Vk12SetComputeRootDescriptorTable(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_DESCRIPTOR_HANDLE h)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || idx >= EpiVk12RootArgState::MAX_PARAMS) return;
    cl->cmpRoot.tableGpuHandles[idx] = h.ptr;
    cl->cmpRoot.descDirty = true;
}

static void APIENTRY Vk12SetGraphicsRootBufferView(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || idx >= EpiVk12RootArgState::MAX_PARAMS) return;
    cl->gfxRoot.rootDescGpuVas[idx] = va;
    cl->gfxRoot.descDirty = true;
}

static void APIENTRY Vk12SetComputeRootBufferView(
    D3D12DDI_HCOMMANDLIST hCl, UINT idx, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || idx >= EpiVk12RootArgState::MAX_PARAMS) return;
    cl->cmpRoot.rootDescGpuVas[idx] = va;
    cl->cmpRoot.descDirty = true;
}

static void APIENTRY Vk12ClearRootArguments(D3D12DDI_HCOMMANDLIST hCl)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl) return;
    cl->gfxRoot.Reset();
    cl->cmpRoot.Reset();
}

// ---- Descriptor Set Allocation & Population for Draw / Dispatch ----

static EpiVk12DescriptorHeap* FindDescriptorHeapById(EpiVk12CommandList* cl, uint32_t heapId)
{
    if (!cl || !heapId) return nullptr;
    for (uint32_t i = 0; i < cl->numBoundHeaps; ++i) {
        if (cl->boundHeaps[i] && cl->boundHeaps[i]->heapId == heapId) return cl->boundHeaps[i];
    }
    EpiVk12Device* d = cl->dev;
    EpiVk12DescriptorHeap* found = nullptr;
    AcquireSRWLockShared(&d->devLock);
    auto it = d->descHeaps.find(heapId);
    if (it != d->descHeaps.end()) found = it->second;
    ReleaseSRWLockShared(&d->devLock);
    return found;
}

static VkDescriptorSet BuildAndPopulateDescriptorSet(
    EpiVk12CommandList* cl, EpiVk12RootSignature* rs, const EpiVk12RootArgState& state)
{
    if (!cl || !cl->dev || !cl->alloc || !rs || !rs->setLayout || rs->plan.set0Bindings.empty()) {
        return VK_NULL_HANDLE;
    }
    EpiVk12Device* d = cl->dev;

    struct PendingWrite {
        uint32_t binding;
        uint32_t arrayElem;
        VkDescriptorType type;
        uint8_t kind; // 0 = buf, 1 = img, 2 = texel
        uint32_t idx;
    };

    std::vector<VkDescriptorBufferInfo> bufInfos;
    std::vector<VkDescriptorImageInfo> imgInfos;
    std::vector<VkBufferView> texelViews;
    std::vector<PendingWrite> pending;

    auto addBuf = [&](uint32_t binding, uint32_t elem, VkDescriptorType dt, VkBuffer b, VkDeviceSize off, VkDeviceSize rng) {
        const uint32_t idx = (uint32_t)bufInfos.size();
        bufInfos.push_back({ b, off, rng });
        pending.push_back({ binding, elem, dt, 0u, idx });
    };
    auto addImg = [&](uint32_t binding, uint32_t elem, VkDescriptorType dt, VkSampler samp, VkImageView iv, VkImageLayout lay) {
        const uint32_t idx = (uint32_t)imgInfos.size();
        imgInfos.push_back({ samp, iv, lay });
        pending.push_back({ binding, elem, dt, 1u, idx });
    };
    auto addTexel = [&](uint32_t binding, uint32_t elem, VkDescriptorType dt, VkBufferView bv) {
        const uint32_t idx = (uint32_t)texelViews.size();
        texelViews.push_back(bv);
        pending.push_back({ binding, elem, dt, 2u, idx });
    };

    const size_t nParams = rs->plan.params.size();
    for (size_t pi = 0; pi < nParams && pi < EpiVk12RootArgState::MAX_PARAMS; ++pi) {
        const auto& pp = rs->plan.params[pi];
        if (pp.type == EpiVk12RsParamType::Cbv ||
            pp.type == EpiVk12RsParamType::Srv ||
            pp.type == EpiVk12RsParamType::Uav) {
            const uint64_t va = state.rootDescGpuVas[pi];
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceSize off = 0, rem = 0;
            const VkDescriptorType dt = (pp.type == EpiVk12RsParamType::Cbv)
                                            ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                            : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            if (ResolveGpuVaToBuffer(d, va, &buf, &off, &rem) && buf && rem > 0) {
                addBuf(pp.rootDescBinding, 0u, dt, buf, off, rem);
            } else if (d->hasNullDescriptor) {
                addBuf(pp.rootDescBinding, 0u, dt, VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE);
            } else if (!d->hasDescriptorPartiallyBound && d->dummyBuf) {
                addBuf(pp.rootDescBinding, 0u, dt, d->dummyBuf, 0u, 4096u);
            }
        } else if (pp.type == EpiVk12RsParamType::Table) {
            const uint64_t gpuHandle = state.tableGpuHandles[pi];
            uint32_t heapId = 0, baseSlot = 0;
            if (!EpiVk12DecodeGpuHandle(gpuHandle, &heapId, &baseSlot)) continue;
            EpiVk12DescriptorHeap* heap = FindDescriptorHeapById(cl, heapId);
            if (!heap || !heap->slots) continue;

            for (const auto& rp : pp.ranges) {
                for (uint32_t k = 0; k < rp.arrayCount; ++k) {
                    const uint64_t slotIdx = (uint64_t)baseSlot + (uint64_t)rp.tableOffset + (uint64_t)k;
                    if (slotIdx >= heap->numDescriptors) break;
                    const EpiVk12Descriptor& desc = heap->slots[slotIdx];
                    if (desc.kind == EpiVk12DescKind::Empty) continue;

                    if (rp.type == EpiVk12RsRangeType::Cbv && desc.kind == EpiVk12DescKind::Cbv) {
                        VkBuffer buf = VK_NULL_HANDLE;
                        VkDeviceSize off = 0, rem = 0;
                        if (ResolveGpuVaToBuffer(d, desc.gpuVa, &buf, &off, &rem) && buf && rem > 0) {
                            const VkDeviceSize rng = (desc.byteSize && desc.byteSize <= rem) ? desc.byteSize : rem;
                            if (k < rp.scalarSlots) {
                                addBuf(rp.scalarBaseBinding + k, 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, buf, off, rng);
                            }
                            if (rp.hasSeparateArray) {
                                addBuf(rp.arrayBaseBinding, k, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, buf, off, rng);
                            }
                        } else if (d->hasNullDescriptor) {
                            if (k < rp.scalarSlots) addBuf(rp.scalarBaseBinding + k, 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE);
                            if (rp.hasSeparateArray) addBuf(rp.arrayBaseBinding, k, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE);
                        } else if (!d->hasDescriptorPartiallyBound && d->dummyBuf) {
                            if (k < rp.scalarSlots) addBuf(rp.scalarBaseBinding + k, 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, d->dummyBuf, 0u, 4096u);
                            if (rp.hasSeparateArray) addBuf(rp.arrayBaseBinding, k, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, d->dummyBuf, 0u, 4096u);
                        }
                    } else if (rp.type == EpiVk12RsRangeType::Sampler && desc.kind == EpiVk12DescKind::Sampler) {
                        const VkSampler samp = desc.sampler ? desc.sampler : d->dummySampler;
                        if (samp) {
                            if (k < rp.scalarSlots) {
                                addImg(rp.scalarBaseBinding + k, 0u, VK_DESCRIPTOR_TYPE_SAMPLER, samp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED);
                            }
                            if (rp.hasSeparateArray) {
                                addImg(rp.arrayBaseBinding, k, VK_DESCRIPTOR_TYPE_SAMPLER, samp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED);
                            }
                        }
                    } else if (rp.type == EpiVk12RsRangeType::Srv || rp.type == EpiVk12RsRangeType::Uav) {
                        const bool isUav = (rp.type == EpiVk12RsRangeType::Uav);
                        const VkDescriptorType dtImg   = isUav ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                        const VkDescriptorType dtTexel = isUav ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
                        if (desc.res && desc.res->isBuffer) {
                            if ((desc.descFlags & EPI_VK12_DESC_FLAG_TYPED_BUF) && desc.bufView) {
                                if (k < rp.scalarSlots) addTexel(rp.scalarBaseBinding + k * 3u + 2u, 0u, dtTexel, desc.bufView);
                                if (rp.hasSeparateArray) addTexel(rp.arrayBaseBinding + 2u, k, dtTexel, desc.bufView);
                            } else {
                                VkBuffer buf = VK_NULL_HANDLE;
                                VkDeviceSize off = 0, rem = 0;
                                if (ResolveGpuVaToBuffer(d, desc.gpuVa, &buf, &off, &rem) && buf && rem > 0) {
                                    const VkDeviceSize rng = (desc.byteSize && desc.byteSize <= rem) ? desc.byteSize : rem;
                                    if (k < rp.scalarSlots) {
                                        addBuf(rp.scalarBaseBinding + k * 3u + 1u, 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, buf, off, rng);
                                    }
                                    if (rp.hasSeparateArray) {
                                        addBuf(rp.arrayBaseBinding + 1u, k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, buf, off, rng);
                                    }
                                }
                            }
                        } else if (desc.imgView && desc.res && desc.res->img) {
                            if (!desc.res->imgInitialized) {
                                EndRenderingIfActive(cl);
                                EnsureImageGeneral(d, cl->cmd, desc.res);
                            }
                            if (k < rp.scalarSlots) {
                                addImg(rp.scalarBaseBinding + k * 3u + 0u, 0u, dtImg, VK_NULL_HANDLE, desc.imgView, VK_IMAGE_LAYOUT_GENERAL);
                            }
                            if (rp.hasSeparateArray) {
                                addImg(rp.arrayBaseBinding + 0u, k, dtImg, VK_NULL_HANDLE, desc.imgView, VK_IMAGE_LAYOUT_GENERAL);
                            }
                        } else if (!desc.res && (desc.kind == EpiVk12DescKind::Srv || desc.kind == EpiVk12DescKind::Uav)) {
                            // Tier 2 explicit NULL SRV / UAV descriptor: bind VK_NULL_HANDLE across all 3 sub-slots
                            // when VK_EXT_robustness2::nullDescriptor is active (reads -> 0, writes -> dropped).
                            if (d->hasNullDescriptor) {
                                if (k < rp.scalarSlots) {
                                    addImg(rp.scalarBaseBinding + k * 3u + 0u, 0u, dtImg, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
                                    addBuf(rp.scalarBaseBinding + k * 3u + 1u, 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE);
                                    addTexel(rp.scalarBaseBinding + k * 3u + 2u, 0u, dtTexel, VK_NULL_HANDLE);
                                }
                                if (rp.hasSeparateArray) {
                                    addImg(rp.arrayBaseBinding + 0u, k, dtImg, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
                                    addBuf(rp.arrayBaseBinding + 1u, k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE);
                                    addTexel(rp.arrayBaseBinding + 2u, k, dtTexel, VK_NULL_HANDLE);
                                }
                            } else if (!d->hasDescriptorPartiallyBound && d->dummyBuf) {
                                if (k < rp.scalarSlots) {
                                    addBuf(rp.scalarBaseBinding + k * 3u + 1u, 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, d->dummyBuf, 0u, 4096u);
                                    if (d->dummyBufView) addTexel(rp.scalarBaseBinding + k * 3u + 2u, 0u, dtTexel, d->dummyBufView);
                                }
                                if (rp.hasSeparateArray) {
                                    addBuf(rp.arrayBaseBinding + 1u, k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, d->dummyBuf, 0u, 4096u);
                                    if (d->dummyBufView) addTexel(rp.arrayBaseBinding + 2u, k, dtTexel, d->dummyBufView);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    VkDescriptorSet ds = AllocDescSetFromAllocator(cl->alloc, rs);
    if (!ds) return VK_NULL_HANDLE;

    if (!pending.empty()) {
        std::vector<VkWriteDescriptorSet> writes(pending.size());
        for (size_t i = 0; i < pending.size(); ++i) {
            auto& w = writes[i];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = ds;
            w.dstBinding = pending[i].binding;
            w.dstArrayElement = pending[i].arrayElem;
            w.descriptorCount = 1;
            w.descriptorType = pending[i].type;
            if (pending[i].kind == 0u) w.pBufferInfo = &bufInfos[pending[i].idx];
            else if (pending[i].kind == 1u) w.pImageInfo = &imgInfos[pending[i].idx];
            else w.pTexelBufferView = &texelViews[pending[i].idx];
        }
        d->vk.UpdateDescriptorSets(d->dev, (uint32_t)writes.size(), writes.data(), 0, nullptr);
    }
    return ds;
}

// ---- Lazy Dynamic Rendering + Draw & Dispatch ----

static void EnsureRenderingActive(EpiVk12CommandList* cl, uint32_t& outW, uint32_t& outH)
{
    EpiVk12Device* d = cl->dev;
    outW = 1u;
    outH = 1u;

    // Determine render target dimensions from first valid RTV or DSV.
    uint32_t layerCount = 1u;
    for (uint32_t i = 0; i < cl->numRtvs; ++i) {
        const auto* rtv = reinterpret_cast<const EpiVk12Descriptor*>(cl->rtvs[i].ptr);
        if (rtv && rtv->kind == EpiVk12DescKind::Rtv && rtv->res && rtv->res->img) {
            outW = EpiVk12MipDim((uint32_t)rtv->res->desc.Width, rtv->sizeOrMip);
            outH = EpiVk12MipDim(rtv->res->desc.Height, rtv->sizeOrMip);
            layerCount = rtv->layerCount ? rtv->layerCount : 1u;
            break;
        }
    }
    if (outW == 1u && outH == 1u && cl->hasDsv) {
        const auto* dsv = reinterpret_cast<const EpiVk12Descriptor*>(cl->dsv.ptr);
        if (dsv && dsv->kind == EpiVk12DescKind::Dsv && dsv->res && dsv->res->img) {
            outW = EpiVk12MipDim((uint32_t)dsv->res->desc.Width, dsv->sizeOrMip);
            outH = EpiVk12MipDim(dsv->res->desc.Height, dsv->sizeOrMip);
            layerCount = dsv->layerCount ? dsv->layerCount : 1u;
        }
    }

    if (cl->renderingActive) return;

    // Transition all bound RTVs / DSV to GENERAL outside dynamic rendering.
    VkRenderingAttachmentInfo colorAtts[8] = {};
    for (uint32_t i = 0; i < cl->numRtvs; ++i) {
        colorAtts[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        const auto* rtv = reinterpret_cast<const EpiVk12Descriptor*>(cl->rtvs[i].ptr);
        if (rtv && rtv->kind == EpiVk12DescKind::Rtv && rtv->res && rtv->res->img && rtv->imgView) {
            EnsureImageGeneral(d, cl->cmd, rtv->res);
            colorAtts[i].imageView = rtv->imgView;
            colorAtts[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            colorAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            colorAtts[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (rtv->res->hAlloc) {
                rtv->res->imgDirtyToKmd = true;
                cl->kmdDirtyOnSubmit.push_back(rtv->res);
            }
        } else {
            colorAtts[i].imageView = VK_NULL_HANDLE;
            colorAtts[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            colorAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            colorAtts[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
    }

    VkRenderingAttachmentInfo depthAtt = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingAttachmentInfo stencilAtt = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    bool bindDepth = false, bindStencil = false;
    if (cl->hasDsv) {
        const auto* dsv = reinterpret_cast<const EpiVk12Descriptor*>(cl->dsv.ptr);
        if (dsv && dsv->kind == EpiVk12DescKind::Dsv && dsv->res && dsv->res->img && dsv->imgView) {
            EnsureImageGeneral(d, cl->cmd, dsv->res);
            if (dsv->res->fmtInfo.isDepth) {
                depthAtt.imageView = dsv->imgView;
                depthAtt.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                bindDepth = true;
            }
            if (dsv->res->fmtInfo.isStencil) {
                stencilAtt.imageView = dsv->imgView;
                stencilAtt.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                stencilAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                stencilAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                bindStencil = true;
            }
        }
    }

    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { outW, outH } };
    ri.layerCount = layerCount;
    ri.colorAttachmentCount = cl->numRtvs;
    ri.pColorAttachments = cl->numRtvs ? colorAtts : nullptr;
    ri.pDepthAttachment = bindDepth ? &depthAtt : nullptr;
    ri.pStencilAttachment = bindStencil ? &stencilAtt : nullptr;

    d->vk.CmdBeginRendering(cl->cmd, &ri);
    cl->renderingActive = true;

    if (cl->activeOccHeap && cl->activeOccHeap->pool && !cl->activeOccStartedInVk && !cl->activeOccCompletedAny) {
        const VkQueryControlFlags qflags = (!cl->activeOccBinary && d->hasOcclusionQueryPrecise)
                                               ? VK_QUERY_CONTROL_PRECISE_BIT
                                               : 0u;
        d->vk.CmdBeginQuery(cl->cmd, cl->activeOccHeap->pool, cl->activeOccIndex, qflags);
        cl->activeOccStartedInVk = true;
    }
}

static bool PrepareGraphicsDraw(EpiVk12CommandList* cl)
{
    if (!cl || !cl->dev || !cl->recording) return false;
    EpiVk12Device* d = cl->dev;
    EpiVk12PipelineState* pso = cl->curPso;
    if (!pso || pso->isCompute || !pso->pipeline) return false;

    EpiVk12RootSignature* rs = cl->gfxRoot.rootSig ? cl->gfxRoot.rootSig : pso->rootSig;
    VkDescriptorSet ds = BuildAndPopulateDescriptorSet(cl, rs, cl->gfxRoot);

    uint32_t rtW = 1u, rtH = 1u;
    EnsureRenderingActive(cl, rtW, rtH);

    d->vk.CmdBindPipeline(cl->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pso->pipeline);

    if (rs && rs->plan.totalPushWords > 0u) {
        const uint32_t maxPush = d->limits.maxPushConstantsSize ? d->limits.maxPushConstantsSize : 128u;
        const uint32_t pushBytes = std::min(rs->plan.totalPushWords * 4u, maxPush);
        if (pushBytes > 0u) {
            d->vk.CmdPushConstants(cl->cmd, pso->layout, VK_SHADER_STAGE_ALL, 0, pushBytes, cl->gfxRoot.pushWords);
        }
    }
    if (ds != VK_NULL_HANDLE) {
        d->vk.CmdBindDescriptorSets(cl->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pso->layout, 0, 1, &ds, 0, nullptr);
    }

    // Dynamic viewport with negative height (VK_KHR_maintenance1 core) -> exact D3D12 Y-up NDC + CW winding!
    VkViewport vp = {};
    if (cl->numViewports > 0u) {
        const auto& v = cl->viewports[0];
        vp.x = v.TopLeftX;
        vp.y = v.TopLeftY + v.Height;
        vp.width = v.Width;
        vp.height = (v.Height != 0.0f) ? -v.Height : 0.0f;
        vp.minDepth = v.MinDepth;
        vp.maxDepth = v.MaxDepth;
    } else {
        vp.x = 0.0f;
        vp.y = (float)rtH;
        vp.width = (float)rtW;
        vp.height = -(float)rtH;
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
    }
    d->vk.CmdSetViewport(cl->cmd, 0, 1, &vp);

    // Dynamic scissor
    VkRect2D sc = {};
    if (cl->numScissors > 0u) {
        const int32_t l = cl->scissors[0].left > 0 ? cl->scissors[0].left : 0;
        const int32_t t = cl->scissors[0].top > 0 ? cl->scissors[0].top : 0;
        const int32_t r = cl->scissors[0].right;
        const int32_t b = cl->scissors[0].bottom;
        sc.offset = { l, t };
        sc.extent = { (r > l) ? (uint32_t)(r - l) : 0u, (b > t) ? (uint32_t)(b - t) : 0u };
    } else {
        sc.offset = { 0, 0 };
        sc.extent = { rtW, rtH };
    }
    d->vk.CmdSetScissor(cl->cmd, 0, 1, &sc);

    d->vk.CmdSetBlendConstants(cl->cmd, cl->blendFactor);
    d->vk.CmdSetStencilReference(cl->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, cl->stencilRef);

    bool isStrip = false;
    const VkPrimitiveTopology dynTopo = ConvertDynamicTopology(cl->topology, isStrip);
    d->vk.CmdSetPrimitiveTopology(cl->cmd, dynTopo);
    const VkBool32 restart = (isStrip && pso->ibStripCut != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED)
                                 ? VK_TRUE
                                 : VK_FALSE;
    d->vk.CmdSetPrimitiveRestartEnable(cl->cmd, restart);

    // Bind vertex buffers with dynamic stride via Vulkan 1.3 vkCmdBindVertexBuffers2.
    if (pso->numVertexBindings > 0u && cl->maxVbSlot > 0u) {
        for (uint32_t slot = 0; slot < cl->maxVbSlot && slot < 32u; ++slot) {
            const auto& vb = cl->vbs[slot];
            if (!vb.BufferLocation) continue;
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceSize off = 0, rem = 0;
            if (ResolveGpuVaToBuffer(d, vb.BufferLocation, &buf, &off, &rem) && buf && rem > 0) {
                const VkDeviceSize sz = (vb.SizeInBytes && vb.SizeInBytes <= rem) ? (VkDeviceSize)vb.SizeInBytes : rem;
                const VkDeviceSize stride = vb.StrideInBytes;
                d->vk.CmdBindVertexBuffers2(cl->cmd, slot, 1, &buf, &off, &sz, &stride);
            }
        }
    }
    return true;
}

static void APIENTRY Vk12DrawInstanced(
    D3D12DDI_HCOMMANDLIST hCl, UINT vertexCountPerInstance, UINT instanceCount,
    UINT startVertexLocation, UINT startInstanceLocation)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!PrepareGraphicsDraw(cl)) return;
    cl->dev->vk.CmdDraw(cl->cmd, vertexCountPerInstance, instanceCount, startVertexLocation, startInstanceLocation);
    InterlockedIncrement(&cl->dev->cntDraws);
}

static void APIENTRY Vk12DrawIndexedInstanced(
    D3D12DDI_HCOMMANDLIST hCl, UINT indexCountPerInstance, UINT instanceCount,
    UINT startIndexLocation, INT baseVertexLocation, UINT startInstanceLocation)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!PrepareGraphicsDraw(cl) || !cl->hasIb) return;
    VkBuffer ibBuf = VK_NULL_HANDLE;
    VkDeviceSize ibOff = 0, ibRem = 0;
    if (!ResolveGpuVaToBuffer(cl->dev, cl->ib.BufferLocation, &ibBuf, &ibOff, &ibRem) || !ibBuf) return;
    const VkIndexType idxType = (cl->ib.Format == DXGI_FORMAT_R16_UINT) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    cl->dev->vk.CmdBindIndexBuffer(cl->cmd, ibBuf, ibOff, idxType);
    cl->dev->vk.CmdDrawIndexed(cl->cmd, indexCountPerInstance, instanceCount,
                               startIndexLocation, baseVertexLocation, startInstanceLocation);
    InterlockedIncrement(&cl->dev->cntDraws);
}

static bool PrepareComputeDispatch(EpiVk12CommandList* cl)
{
    if (!cl || !cl->dev || !cl->recording) return false;
    EpiVk12Device* d = cl->dev;
    EpiVk12PipelineState* pso = cl->curPso;
    if (!pso || !pso->isCompute || !pso->pipeline) return false;

    EndRenderingIfActive(cl);

    EpiVk12RootSignature* rs = cl->cmpRoot.rootSig ? cl->cmpRoot.rootSig : pso->rootSig;
    VkDescriptorSet ds = BuildAndPopulateDescriptorSet(cl, rs, cl->cmpRoot);

    d->vk.CmdBindPipeline(cl->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pso->pipeline);
    if (rs && rs->plan.totalPushWords > 0u) {
        const uint32_t maxPush = d->limits.maxPushConstantsSize ? d->limits.maxPushConstantsSize : 128u;
        const uint32_t pushBytes = std::min(rs->plan.totalPushWords * 4u, maxPush);
        if (pushBytes > 0u) {
            d->vk.CmdPushConstants(cl->cmd, pso->layout, VK_SHADER_STAGE_ALL, 0, pushBytes, cl->cmpRoot.pushWords);
        }
    }
    if (ds != VK_NULL_HANDLE) {
        d->vk.CmdBindDescriptorSets(cl->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pso->layout, 0, 1, &ds, 0, nullptr);
    }
    return true;
}

static void APIENTRY Vk12Dispatch(D3D12DDI_HCOMMANDLIST hCl, UINT x, UINT y, UINT z)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!x || !y || !z || !PrepareComputeDispatch(cl)) return;
    cl->dev->vk.CmdDispatch(cl->cmd, x, y, z);
    InterlockedIncrement(&cl->dev->cntDispatches);
}

static void APIENTRY Vk12ExecuteIndirect(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_HCOMMANDSIGNATURE hCmdSig,
    UINT maxCommandCount,
    D3D12DDIARG_BUFFER_PLACEMENT argumentBuffer,
    D3D12DDIARG_BUFFER_PLACEMENT countBuffer)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* sig = static_cast<EpiVk12CommandSignature*>(hCmdSig.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !sig || !sig->layout.valid || maxCommandCount == 0u) return;

    auto* argRes = static_cast<EpiVk12Resource*>(argumentBuffer.BaseAddress.UMD.hResource.pDrvPrivate);
    if (!argRes || !argRes->buf) return;
    auto* cntRes = static_cast<EpiVk12Resource*>(countBuffer.BaseAddress.UMD.hResource.pDrvPrivate);
    const bool hasCount = (cntRes != nullptr && cntRes->buf != VK_NULL_HANDLE);
    const VkDeviceSize argOff = argumentBuffer.BaseAddress.UMD.Offset + sig->layout.actionOffset;
    const VkDeviceSize cntOff = countBuffer.BaseAddress.UMD.Offset;
    const uint32_t stride = sig->byteStride;
    EpiVk12Device* d = cl->dev;

    switch (sig->layout.actionOp) {
    case EpiVk12IndirectOp::Draw:
        if (!PrepareGraphicsDraw(cl)) return;
        if (hasCount && d->hasDrawIndirectCount && d->vk.CmdDrawIndirectCount) {
            d->vk.CmdDrawIndirectCount(cl->cmd, argRes->buf, argOff, cntRes->buf, cntOff, maxCommandCount, stride);
        } else if (maxCommandCount == 1u || d->hasMultiDrawIndirect) {
            d->vk.CmdDrawIndirect(cl->cmd, argRes->buf, argOff, maxCommandCount, stride);
        } else {
            for (UINT i = 0; i < maxCommandCount; ++i) {
                d->vk.CmdDrawIndirect(cl->cmd, argRes->buf, argOff + (VkDeviceSize)i * stride, 1u, stride);
            }
        }
        InterlockedIncrement(&d->cntDraws);
        InterlockedIncrement(&d->cntIndirect);
        break;

    case EpiVk12IndirectOp::DrawIndexed: {
        if (!PrepareGraphicsDraw(cl) || !cl->hasIb) return;
        VkBuffer ibBuf = VK_NULL_HANDLE;
        VkDeviceSize ibOff = 0, ibRem = 0;
        if (!ResolveGpuVaToBuffer(d, cl->ib.BufferLocation, &ibBuf, &ibOff, &ibRem) || !ibBuf) return;
        const VkIndexType idxType = (cl->ib.Format == DXGI_FORMAT_R16_UINT) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        d->vk.CmdBindIndexBuffer(cl->cmd, ibBuf, ibOff, idxType);
        if (hasCount && d->hasDrawIndirectCount && d->vk.CmdDrawIndexedIndirectCount) {
            d->vk.CmdDrawIndexedIndirectCount(cl->cmd, argRes->buf, argOff, cntRes->buf, cntOff, maxCommandCount, stride);
        } else if (maxCommandCount == 1u || d->hasMultiDrawIndirect) {
            d->vk.CmdDrawIndexedIndirect(cl->cmd, argRes->buf, argOff, maxCommandCount, stride);
        } else {
            for (UINT i = 0; i < maxCommandCount; ++i) {
                d->vk.CmdDrawIndexedIndirect(cl->cmd, argRes->buf, argOff + (VkDeviceSize)i * stride, 1u, stride);
            }
        }
        InterlockedIncrement(&d->cntDraws);
        InterlockedIncrement(&d->cntIndirect);
        break;
    }

    case EpiVk12IndirectOp::Dispatch:
        if (!PrepareComputeDispatch(cl)) return;
        for (UINT i = 0; i < maxCommandCount; ++i) {
            d->vk.CmdDispatchIndirect(cl->cmd, argRes->buf, argOff + (VkDeviceSize)i * stride);
        }
        InterlockedIncrement(&d->cntDispatches);
        InterlockedIncrement(&d->cntIndirect);
        break;

    default:
        break;
    }
}

static void APIENTRY Vk12CmdListBlt(D3D12DDI_HCOMMANDLIST hCl, const D3D12DDIARG_BLT* p)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !p) return;
    auto* dst = static_cast<EpiVk12Resource*>(p->hDstResource.pDrvPrivate);
    auto* src = static_cast<EpiVk12Resource*>(p->hSrcResource.pDrvPrivate);
    if (!dst || !src || !dst->img || !src->img) return;
    if (p->SrcRight <= p->SrcLeft || p->SrcBottom <= p->SrcTop ||
        p->DstRight <= p->DstLeft || p->DstBottom <= p->DstTop) return;

    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;
    EnsureImageGeneral(d, cl->cmd, src);
    EnsureImageGeneral(d, cl->cmd, dst);

    const UINT smips = src->desc.MipLevels ? src->desc.MipLevels : 1u;
    const UINT dmips = dst->desc.MipLevels ? dst->desc.MipLevels : 1u;
    const VkImageSubresourceLayers ss = { VK_IMAGE_ASPECT_COLOR_BIT, p->SrcSubresource % smips, p->SrcSubresource / smips, 1u };
    const VkImageSubresourceLayers ds = { VK_IMAGE_ASPECT_COLOR_BIT, p->DstSubresource % dmips, p->DstSubresource / dmips, 1u };
    const uint32_t sw = p->SrcRight - p->SrcLeft, sh = p->SrcBottom - p->SrcTop;
    const uint32_t dw = p->DstRight - p->DstLeft, dh = p->DstBottom - p->DstTop;

    if (src->desc.SampleDesc.Count > 1u && sw == dw && sh == dh) {
        VkImageResolve r = {};
        r.srcSubresource = ss;
        r.srcOffset = { (int32_t)p->SrcLeft, (int32_t)p->SrcTop, 0 };
        r.dstSubresource = ds;
        r.dstOffset = { (int32_t)p->DstLeft, (int32_t)p->DstTop, 0 };
        r.extent = { sw, sh, 1u };
        d->vk.CmdResolveImage(cl->cmd, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else if (sw == dw && sh == dh && src->fmtInfo.vkFmt == dst->fmtInfo.vkFmt) {
        VkImageCopy c = {};
        c.srcSubresource = ss;
        c.srcOffset = { (int32_t)p->SrcLeft, (int32_t)p->SrcTop, 0 };
        c.dstSubresource = ds;
        c.dstOffset = { (int32_t)p->DstLeft, (int32_t)p->DstTop, 0 };
        c.extent = { sw, sh, 1u };
        d->vk.CmdCopyImage(cl->cmd, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit bl = {};
        bl.srcSubresource = ss;
        bl.srcOffsets[0] = { (int32_t)p->SrcLeft, (int32_t)p->SrcTop, 0 };
        bl.srcOffsets[1] = { (int32_t)p->SrcRight, (int32_t)p->SrcBottom, 1 };
        bl.dstSubresource = ds;
        bl.dstOffsets[0] = { (int32_t)p->DstLeft, (int32_t)p->DstTop, 0 };
        bl.dstOffsets[1] = { (int32_t)p->DstRight, (int32_t)p->DstBottom, 1 };
        d->vk.CmdBlitImage(cl->cmd, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                           (sw == dw && sh == dh) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }

    if (dst->hAlloc) {
        dst->imgDirtyToKmd = true;
        cl->kmdDirtyOnSubmit.push_back(dst);
    }
    InterlockedIncrement(&d->cntCopies);
}

static void WaitQueueTimelineIdle(EpiVk12CommandQueue* q);

// D3D12 Present command-list DDI (called by DXGI before KMD present).
static void APIENTRY Vk12CmdListPresent(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_HCOMMANDQUEUE hQueue,
    const D3D12DDIARG_PRESENT_0001* pArgs,
    D3D12DDI_PRESENT_0003* pOut)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    if (!pOut) return;
    memset(pOut, 0, sizeof(*pOut));
    pOut->BackBufferMultiplicity = 1;
    if (!cl || !q || !pArgs) return;
    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;

    pOut->hContext = q->hContext;
    EpiVk12Resource* src = (pArgs->SurfacesToPresent > 0 && pArgs->phSurfacesToPresent)
                               ? static_cast<EpiVk12Resource*>(pArgs->phSurfacesToPresent[0].hSurface.pDrvPrivate)
                               : nullptr;
    EpiVk12Resource* dst = static_cast<EpiVk12Resource*>(pArgs->hDstResource.pDrvPrivate);
    if (src) {
        if (!src->hAlloc && !src->isBuffer && src->img && src->hRt.handle &&
            EpiVk12DdiFormat(src->desc.Format) != D3DDDIFMT_UNKNOWN) {
            if (CreateKmdSurfaceAlloc(d, src, false, true)) src->imgDirtyToKmd = true;
        }
        pOut->hSrcAllocation = src->hAlloc;
        if (src->img && src->kmdBuf) {
            if (src->imgDirtyToKmd) {
                if (cl->recording) {
                    RecordKmdPublish(d, cl->cmd, src);
                    pOut->AddedGpuWork = TRUE;
                } else {
                    PublishKmdSurfaceImmediate(d, src);
                }
            } else {
                // Already published during command list close; ensure Vulkan GPU execution completed.
                AcquireSRWLockExclusive(&q->submitLock);
                WaitQueueTimelineIdle(q);
                ReleaseSRWLockExclusive(&q->submitLock);
            }
        } else if (src->img && src->kmdMap) {
            AcquireSRWLockExclusive(&q->submitLock);
            WaitQueueTimelineIdle(q);
            ReleaseSRWLockExclusive(&q->submitLock);
            PublishKmdSurfaceImmediate(d, src);
        }
        if (!src->hAlloc) {
            EpiVk12Log("CmdListPresent: src has hAlloc=0 (%llux%u fmt=%u)",
                       (unsigned long long)src->desc.Width, src->desc.Height, (UINT)src->desc.Format);
        }
    }
    if (dst) pOut->hDstAllocation = dst->hAlloc;

    const LONG n = InterlockedIncrement(&d->cntPresents);
    if (n <= 8 || (n % 300) == 0) {
        EpiVk12LogVerbose("CmdListPresent #%ld src=0x%X dst=0x%X fl=0x%X kmdBuf=%d addedWork=%d draws=%ld clears=%ld",
                          n, pOut->hSrcAllocation, pOut->hDstAllocation, pArgs->Flags.Value,
                          (int)(src && src->kmdBuf != VK_NULL_HANDLE), (int)pOut->AddedGpuWork,
                          d->cntDraws, d->cntClears);
    }
}

// ---- Query Heaps & Command Signatures ----

static SIZE_T APIENTRY Vk12CalcPrivateQueryHeapSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_QUERY_HEAP_0001*)
{
    return sizeof(EpiVk12QueryHeap);
}

static HRESULT APIENTRY Vk12CreateQueryHeap(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATE_QUERY_HEAP_0001* pDesc, D3D12DDI_HQUERYHEAP hQh)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !pDesc || !hQh.pDrvPrivate || pDesc->Count == 0u) return E_INVALIDARG;
    const uint32_t mapped = EpiVk12QueryHeapTypeToVk((uint32_t)pDesc->Type);
    if (mapped == EPI_VK12_VK_QUERY_TYPE_UNSUPPORTED) return E_INVALIDARG;

    auto* qh = new (hQh.pDrvPrivate) EpiVk12QueryHeap();
    qh->type = pDesc->Type;
    qh->count = pDesc->Count;
    qh->vkType = (VkQueryType)mapped;

    VkQueryPoolCreateInfo ci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    ci.queryType = qh->vkType;
    ci.queryCount = qh->count;
    if (qh->vkType == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
        if (!d->hasPipelineStatisticsQuery) {
            qh->~EpiVk12QueryHeap();
            return E_NOTIMPL;
        }
        ci.pipelineStatistics = 0x7FFu;
    }

    if (d->vk.CreateQueryPool(d->dev, &ci, nullptr, &qh->pool) != VK_SUCCESS) {
        qh->~EpiVk12QueryHeap();
        return E_OUTOFMEMORY;
    }
    if (d->hasHostQueryReset && d->vk.ResetQueryPool) {
        d->vk.ResetQueryPool(d->dev, qh->pool, 0u, qh->count);
    }
    return S_OK;
}

static void APIENTRY Vk12DestroyQueryHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HQUERYHEAP hQh)
{
    EpiVk12Device* d = Dev(hDev);
    auto* qh = static_cast<EpiVk12QueryHeap*>(hQh.pDrvPrivate);
    if (!qh) return;
    if (d && d->dev && qh->pool && d->vk.DestroyQueryPool) {
        d->vk.DestroyQueryPool(d->dev, qh->pool, nullptr);
    }
    qh->pool = VK_NULL_HANDLE;
    qh->~EpiVk12QueryHeap();
}

static void APIENTRY Vk12BeginQuery(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HQUERYHEAP hQh, D3D12DDI_QUERY_TYPE qType, UINT idx)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* qh = static_cast<EpiVk12QueryHeap*>(hQh.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !qh || !qh->pool || idx >= qh->count) return;
    EpiVk12Device* d = cl->dev;

    if (qType == D3D12DDI_QUERY_TYPE_OCCLUSION || qType == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) {
        if (!cl->renderingActive) d->vk.CmdResetQueryPool(cl->cmd, qh->pool, idx, 1u);
        cl->activeOccHeap = qh;
        cl->activeOccIndex = idx;
        cl->activeOccBinary = (qType == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION);
        cl->activeOccStartedInVk = false;
        cl->activeOccCompletedAny = false;
        if (cl->renderingActive) {
            const VkQueryControlFlags fl = (!cl->activeOccBinary && d->hasOcclusionQueryPrecise)
                                               ? VK_QUERY_CONTROL_PRECISE_BIT : 0u;
            d->vk.CmdBeginQuery(cl->cmd, qh->pool, idx, fl);
            cl->activeOccStartedInVk = true;
        }
    } else if (qType == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS && qh->vkType == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
        EndRenderingIfActive(cl);
        d->vk.CmdResetQueryPool(cl->cmd, qh->pool, idx, 1u);
        d->vk.CmdBeginQuery(cl->cmd, qh->pool, idx, 0u);
    }
}

static void APIENTRY Vk12EndQuery(
    D3D12DDI_HCOMMANDLIST hCl, D3D12DDI_HQUERYHEAP hQh, D3D12DDI_QUERY_TYPE qType, UINT idx)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* qh = static_cast<EpiVk12QueryHeap*>(hQh.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !qh || !qh->pool || idx >= qh->count) return;
    EpiVk12Device* d = cl->dev;

    if (qType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
        EndRenderingIfActive(cl);
        d->vk.CmdResetQueryPool(cl->cmd, qh->pool, idx, 1u);
        d->vk.CmdWriteTimestamp2(cl->cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, qh->pool, idx);
        InterlockedIncrement(&d->cntQueries);
    } else if (qType == D3D12DDI_QUERY_TYPE_OCCLUSION || qType == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) {
        if (cl->activeOccHeap == qh && cl->activeOccIndex == idx) {
            if (cl->activeOccStartedInVk) {
                d->vk.CmdEndQuery(cl->cmd, qh->pool, idx);
                cl->activeOccStartedInVk = false;
                cl->activeOccCompletedAny = true;
            } else if (!cl->activeOccCompletedAny) {
                EndRenderingIfActive(cl);
                d->vk.CmdResetQueryPool(cl->cmd, qh->pool, idx, 1u);
                d->vk.CmdBeginQuery(cl->cmd, qh->pool, idx, 0u);
                d->vk.CmdEndQuery(cl->cmd, qh->pool, idx);
            }
            cl->activeOccHeap = nullptr;
            cl->activeOccCompletedAny = false;
        }
        InterlockedIncrement(&d->cntQueries);
    } else if (qType == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS && qh->vkType == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
        EndRenderingIfActive(cl);
        d->vk.CmdEndQuery(cl->cmd, qh->pool, idx);
        InterlockedIncrement(&d->cntQueries);
    }
}

static void APIENTRY Vk12ResolveQueryData(
    D3D12DDI_HCOMMANDLIST hCl,
    D3D12DDI_HQUERYHEAP hQh,
    D3D12DDI_QUERY_TYPE qType,
    UINT startIdx,
    UINT elemCount,
    D3D12DDI_HRESOURCE hDst,
    UINT64 dstOffset)
{
    auto* cl = static_cast<EpiVk12CommandList*>(hCl.pDrvPrivate);
    auto* qh = static_cast<EpiVk12QueryHeap*>(hQh.pDrvPrivate);
    auto* dst = static_cast<EpiVk12Resource*>(hDst.pDrvPrivate);
    if (!cl || !cl->dev || !cl->recording || !qh || !qh->pool || !dst || !dst->buf) return;
    if (!EpiVk12ValidateQueryRange(qh->count, startIdx, elemCount)) return;
    const uint32_t stride = EpiVk12QueryResultStride((uint32_t)qType);
    if (stride == 0u) return;

    EndRenderingIfActive(cl);
    EpiVk12Device* d = cl->dev;
    d->vk.CmdCopyQueryPoolResults(
        cl->cmd, qh->pool, startIdx, elemCount, dst->buf, dstOffset, stride,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

    VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.memoryBarrierCount = 1u;
    dep.pMemoryBarriers = &mb;
    d->vk.CmdPipelineBarrier2(cl->cmd, &dep);
}

static SIZE_T APIENTRY Vk12CalcPrivateCommandSignatureSize(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001*)
{
    return sizeof(EpiVk12CommandSignature);
}

static HRESULT APIENTRY Vk12CreateCommandSignature(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001* pDesc, D3D12DDI_HCOMMANDSIGNATURE hCs)
{
    if (!pDesc || !hCs.pDrvPrivate || !pDesc->pArgumentDescs || pDesc->NumArgumentDescs == 0u ||
        pDesc->NumArgumentDescs > 64u) {
        return E_INVALIDARG;
    }
    EpiVk12IndirectArgInput inputs[64] = {};
    for (UINT i = 0; i < pDesc->NumArgumentDescs; ++i) {
        inputs[i].type = (uint32_t)pDesc->pArgumentDescs[i].Type;
        inputs[i].num32BitValues = (inputs[i].type == EPI_VK12_INDIRECT_CONSTANT)
                                       ? pDesc->pArgumentDescs[i].Constant.Num32BitValuesToSet : 0u;
    }
    EpiVk12CmdSigLayout layout;
    if (!EpiVk12ParseCommandSignature(
            pDesc->ByteStride, inputs, pDesc->NumArgumentDescs,
            pDesc->hRootSignature.pDrvPrivate != nullptr, layout)) {
        return E_INVALIDARG;
    }
    auto* cs = new (hCs.pDrvPrivate) EpiVk12CommandSignature();
    cs->byteStride = pDesc->ByteStride;
    cs->layout = layout;
    cs->rootSig = static_cast<EpiVk12RootSignature*>(pDesc->hRootSignature.pDrvPrivate);
    cs->args.assign(pDesc->pArgumentDescs, pDesc->pArgumentDescs + pDesc->NumArgumentDescs);
    return S_OK;
}

static void APIENTRY Vk12DestroyCommandSignature(D3D12DDI_HDEVICE, D3D12DDI_HCOMMANDSIGNATURE hCs)
{
    auto* cs = static_cast<EpiVk12CommandSignature*>(hCs.pDrvPrivate);
    if (cs) cs->~EpiVk12CommandSignature();
}

static SIZE_T APIENTRY Vk12StubObjectSize() { return sizeof(EpiVk12StubObject); }

static HRESULT APIENTRY Vk12CreatePipelineLibraryStub(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010*, D3D12DDI_HPIPELINELIBRARY hLib)
{
    if (hLib.pDrvPrivate) new (hLib.pDrvPrivate) EpiVk12StubObject{ 0x53323145u, 5u };
    return S_OK;
}

// ---- Command Queue DDI ----

static SIZE_T APIENTRY Vk12CalcPrivateCommandQueueSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATECOMMANDQUEUE_0001*)
{
    return sizeof(EpiVk12CommandQueue);
}

static HRESULT APIENTRY Vk12CreateCommandQueue(
    D3D12DDI_HDEVICE hDev, const D3D12DDIARG_CREATECOMMANDQUEUE_0001* p)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !p || !p->hDrvCommandQueue.pDrvPrivate) return E_INVALIDARG;
    auto* q = new (p->hDrvCommandQueue.pDrvPrivate) EpiVk12CommandQueue();
    q->dev = d;
    q->hRt = p->hRTCommandQueue;
    q->queueFlags = p->QueueFlags;

    if (d->um22 && d->um22->pfnCreateContextVirtualCb) {
        D3DDDICB_CREATECONTEXTVIRTUAL cc = {};
        cc.NodeOrdinal = 0;
        cc.EngineAffinity = 1;
        const HRESULT hr = d->um22->pfnCreateContextVirtualCb(p->hRTCommandQueue, &cc);
        if (SUCCEEDED(hr)) {
            q->hContext = cc.hContext;
        } else {
            EpiVk12Log("CreateCommandQueue: pfnCreateContextVirtualCb -> 0x%08X", (UINT)hr);
            q->~EpiVk12CommandQueue();
            return hr;
        }
    }

    if (d->kt && d->kt->pfnCreateSynchronizationObject2Cb) {
        D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 cs = {};
        cs.Info.Type = D3DDDI_MONITORED_FENCE;
        cs.Info.MonitoredFence.InitialFenceValue = 0;
        const HRESULT hr = d->kt->pfnCreateSynchronizationObject2Cb(d->hRtDevice.handle, &cs);
        if (SUCCEEDED(hr)) {
            q->hMonitoredFence = cs.hSyncObject;
            q->kmdFenceCpuVa = static_cast<volatile UINT64*>(cs.Info.MonitoredFence.FenceValueCPUVirtualAddress);
        }
    }

    if (d->hasTimeline && d->vk.CreateSemaphore) {
        VkSemaphoreTypeCreateInfo st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
        st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        st.initialValue = 0;
        VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        sci.pNext = &st;
        (void)d->vk.CreateSemaphore(d->dev, &sci, nullptr, &q->timelineSem);
    }

    EpiVk12LogVerbose("CreateCommandQueue S_OK flags=0x%X ctx=%p fence=0x%X", (UINT)q->queueFlags, q->hContext, q->hMonitoredFence);
    return S_OK;
}

static void APIENTRY Vk12DestroyCommandQueue(D3D12DDI_HDEVICE hDev, D3D12DDI_HCOMMANDQUEUE hQueue)
{
    EpiVk12Device* d = Dev(hDev);
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    if (!q) return;
    if (d) {
        if (q->timelineSem) d->vk.DestroySemaphore(d->dev, q->timelineSem, nullptr);
        if (q->hMonitoredFence && d->kt && d->kt->pfnDestroySynchronizationObjectCb) {
            D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds = { q->hMonitoredFence };
            (void)d->kt->pfnDestroySynchronizationObjectCb(d->hRtDevice.handle, &ds);
        }
        if (q->hContext && d->um22 && d->um22->pfnDestroyContextCb) {
            D3DDDICB_DESTROYCONTEXT dc = { q->hContext };
            (void)d->um22->pfnDestroyContextCb(q->hRt, &dc);
        }
    }
    q->~EpiVk12CommandQueue();
}

static void WaitQueueTimelineIdle(EpiVk12CommandQueue* q)
{
    EpiVk12Device* d = q->dev;
    if (!d || d->deviceLost) return;
    if (q->timelineSem && q->timelineValue > 0 && d->vk.WaitSemaphores) {
        VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        wi.semaphoreCount = 1;
        wi.pSemaphores = &q->timelineSem;
        wi.pValues = &q->timelineValue;
        const VkResult vr = d->vk.WaitSemaphores(d->dev, &wi, 5000000000ULL);
        if (vr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
    } else if (d->vk.QueueWaitIdle) {
        const VkResult vr = d->vk.QueueWaitIdle(d->queue);
        if (vr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
    }
}

static void APIENTRY Vk12ExecuteCommandLists(
    D3D12DDI_HCOMMANDQUEUE hQueue, UINT count, const D3D12DDI_HCOMMANDLIST* pCommandLists)
{
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    if (!q || !q->dev || q->dev->deviceLost || !count || !pCommandLists) return;
    EpiVk12Device* d = q->dev;

    std::vector<VkCommandBuffer> cbs;
    cbs.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        auto* cl = static_cast<EpiVk12CommandList*>(pCommandLists[i].pDrvPrivate);
        if (cl && cl->cmd && cl->closed) cbs.push_back(cl->cmd);
    }
    if (cbs.empty()) return;

    AcquireSRWLockExclusive(&q->submitLock);

    VkTimelineSemaphoreSubmitInfo tsi = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = (uint32_t)cbs.size();
    si.pCommandBuffers = cbs.data();

    uint64_t nextVal = 0;
    if (q->timelineSem) {
        nextVal = ++q->timelineValue;
        tsi.signalSemaphoreValueCount = 1;
        tsi.pSignalSemaphoreValues = &nextVal;
        si.pNext = &tsi;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &q->timelineSem;
    }

    const VkResult vr = d->vk.QueueSubmit(d->queue, 1, &si, VK_NULL_HANDLE);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("ExecuteCommandLists vkQueueSubmit(n=%u) -> %d", (UINT)cbs.size(), (int)vr);
        if (vr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
    } else {
        // Turnip submits on its own WDDM context separate from d3d12core's q->hContext.
        // Wait for the Vulkan submission to complete before returning so subsequent
        // d3d12core WDDM monitored-fence signals on q->hContext never race GPU completion.
        WaitQueueTimelineIdle(q);
        if (q->hMonitoredFence && q->hContext && d->kt && d->kt->pfnSignalSynchronizationObjectFromGpu2Cb) {
            const uint64_t kmdVal = ++q->kmdFenceValue;
            D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {};
            sig.ObjectCount = 1;
            sig.ObjectHandleArray = &q->hMonitoredFence;
            sig.BroadcastContextCount = 1;
            sig.BroadcastContextArray = &q->hContext;
            sig.MonitoredFenceValueArray = &kmdVal;
            (void)d->kt->pfnSignalSynchronizationObjectFromGpu2Cb(d->hRtDevice.handle, &sig);
        }
    }

    InterlockedIncrement(&d->cntExecutes);
    ReleaseSRWLockExclusive(&q->submitLock);
}

static void APIENTRY Vk12SignalFence(D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION* pOp)
{
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    if (!q || !pOp) return;
    AcquireSRWLockExclusive(&q->submitLock);
    WaitQueueTimelineIdle(q);
    auto* f = static_cast<EpiVk12Fence*>(pOp->Fence.pDrvPrivate);
    if (f) f->lastValue.store(pOp->Value, std::memory_order_release);
    pOp->PhysicalAdapterMask = 1u;
    ReleaseSRWLockExclusive(&q->submitLock);
}

static void APIENTRY Vk12WaitForFence(D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDIARG_FENCE_OPERATION* pOp)
{
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    if (!q || !pOp) return;
    pOp->PhysicalAdapterMask = 1u;
}

// ---- Sparse / Tiled Resource Queue Operations (UpdateTileMappings / CopyTileMappings -> vkQueueBindSparse) ----

static void SubmitSparseBindOps(
    EpiVk12CommandQueue* q, EpiVk12Resource* r, const std::vector<EpiVk12SparseBindOp>& ops)
{
    if (!q || !q->dev || q->dev->deviceLost || !r || ops.empty()) return;
    EpiVk12Device* d = q->dev;
    if (!d->vk.QueueBindSparse || !d->sparseQueue) return;

    std::vector<VkSparseMemoryBind> bufBinds;
    std::vector<VkSparseMemoryBind> imgOpaqueBinds;
    std::vector<VkSparseImageMemoryBind> imgTileBinds;

    if (r->isBuffer) {
        bufBinds.reserve(ops.size());
        for (const auto& op : ops) {
            VkSparseMemoryBind b = {};
            b.resourceOffset = op.resourceOffset;
            b.size = op.sizeBytes;
            b.memory = reinterpret_cast<VkDeviceMemory>(static_cast<uintptr_t>(op.memHandle));
            b.memoryOffset = op.memHandle ? op.memOffset : 0u;
            b.flags = 0u;
            bufBinds.push_back(b);
        }
    } else {
        const VkImageAspectFlags asp = static_cast<VkImageAspectFlags>(r->tiledLayout.aspectMask);
        for (const auto& op : ops) {
            if (op.isImageTile) {
                VkSparseImageMemoryBind b = {};
                b.subresource = { asp, op.mipLevel, op.arrayLayer };
                b.offset = { (int32_t)op.texelX, (int32_t)op.texelY, 0 };
                b.extent = { op.texelW, op.texelH, 1u };
                b.memory = reinterpret_cast<VkDeviceMemory>(static_cast<uintptr_t>(op.memHandle));
                b.memoryOffset = op.memHandle ? op.memOffset : 0u;
                b.flags = 0u;
                imgTileBinds.push_back(b);
            } else {
                VkSparseMemoryBind b = {};
                b.resourceOffset = op.resourceOffset;
                b.size = op.sizeBytes;
                b.memory = reinterpret_cast<VkDeviceMemory>(static_cast<uintptr_t>(op.memHandle));
                b.memoryOffset = op.memHandle ? op.memOffset : 0u;
                b.flags = 0u;
                imgOpaqueBinds.push_back(b);
            }
        }
    }

    VkSparseBufferMemoryBindInfo bufInfo = {};
    bufInfo.buffer = r->buf;
    bufInfo.bindCount = (uint32_t)bufBinds.size();
    bufInfo.pBinds = bufBinds.empty() ? nullptr : bufBinds.data();

    VkSparseImageOpaqueMemoryBindInfo imgOpaqueInfo = {};
    imgOpaqueInfo.image = r->img;
    imgOpaqueInfo.bindCount = (uint32_t)imgOpaqueBinds.size();
    imgOpaqueInfo.pBinds = imgOpaqueBinds.empty() ? nullptr : imgOpaqueBinds.data();

    VkSparseImageMemoryBindInfo imgTileInfo = {};
    imgTileInfo.image = r->img;
    imgTileInfo.bindCount = (uint32_t)imgTileBinds.size();
    imgTileInfo.pBinds = imgTileBinds.empty() ? nullptr : imgTileBinds.data();

    VkBindSparseInfo bsi = { VK_STRUCTURE_TYPE_BIND_SPARSE_INFO };
    if (r->buf && !bufBinds.empty()) {
        bsi.bufferBindCount = 1u;
        bsi.pBufferBinds = &bufInfo;
    }
    if (r->img && !imgOpaqueBinds.empty()) {
        bsi.imageOpaqueBindCount = 1u;
        bsi.pImageOpaqueBinds = &imgOpaqueInfo;
    }
    if (r->img && !imgTileBinds.empty()) {
        bsi.imageBindCount = 1u;
        bsi.pImageBinds = &imgTileInfo;
    }
    if (!bsi.bufferBindCount && !bsi.imageOpaqueBindCount && !bsi.imageBindCount) return;

    AcquireSRWLockExclusive(&q->submitLock);
    WaitQueueTimelineIdle(q);

    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    (void)d->vk.CreateFence(d->dev, &fci, nullptr, &fence);

    const VkResult vr = d->vk.QueueBindSparse(d->sparseQueue, 1u, &bsi, fence);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("vkQueueBindSparse(buf=%u imgTile=%u imgOpaque=%u) -> %d",
                   (UINT)bufBinds.size(), (UINT)imgTileBinds.size(), (UINT)imgOpaqueBinds.size(), (int)vr);
        if (vr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
    } else if (fence) {
        const VkResult wvr = d->vk.WaitForFences(d->dev, 1u, &fence, VK_TRUE, 5000000000ULL);
        if (wvr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
    } else if (d->vk.QueueWaitIdle) {
        (void)d->vk.QueueWaitIdle(d->sparseQueue);
    }

    if (fence) d->vk.DestroyFence(d->dev, fence, nullptr);
    ReleaseSRWLockExclusive(&q->submitLock);
}

static void APIENTRY Vk12UpdateTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue,
    D3D12DDI_HRESOURCE hResource,
    UINT numTiledResourceRegions,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* pResourceRegionStartCoords,
    const D3D12DDI_TILE_REGION_SIZE* pResourceRegionSizes,
    D3D12DDI_HHEAP hHeap,
    UINT numRanges,
    const D3D12DDI_TILE_RANGE_FLAGS* pRangeFlags,
    const UINT* pHeapStartOffsets,
    const UINT* pRangeTileCounts,
    D3D12DDI_TILE_MAPPING_FLAGS)
{
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    auto* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    auto* heap = static_cast<EpiVk12Heap*>(hHeap.pDrvPrivate);
    if (!q || !q->dev || !r || !r->isReserved || numTiledResourceRegions == 0u) return;

    std::vector<EpiVk12TileCoord> coords;
    if (pResourceRegionStartCoords) {
        coords.resize(numTiledResourceRegions);
        for (UINT i = 0; i < numTiledResourceRegions; ++i) {
            coords[i] = {
                pResourceRegionStartCoords[i].X,
                pResourceRegionStartCoords[i].Y,
                pResourceRegionStartCoords[i].Z,
                pResourceRegionStartCoords[i].Subresource
            };
        }
    }
    std::vector<EpiVk12TileRegion> regions;
    if (pResourceRegionSizes) {
        regions.resize(numTiledResourceRegions);
        for (UINT i = 0; i < numTiledResourceRegions; ++i) {
            regions[i] = {
                pResourceRegionSizes[i].NumTiles,
                pResourceRegionSizes[i].UseBox != FALSE,
                pResourceRegionSizes[i].Width,
                pResourceRegionSizes[i].Height,
                pResourceRegionSizes[i].Depth
            };
        }
    }
    std::vector<uint32_t> flagsVec;
    if (pRangeFlags && numRanges > 0u) {
        flagsVec.resize(numRanges);
        for (UINT i = 0; i < numRanges; ++i) flagsVec[i] = (uint32_t)pRangeFlags[i];
    }

    const uint64_t heapMemH = (heap && heap->mem) ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(heap->mem)) : 0u;
    const uint64_t heapBytes = heap ? (heap->memSize ? heap->memSize : heap->desc.ByteSize) : 0u;

    std::vector<EpiVk12SparseBindOp> ops;
    if (!EpiVk12TranslateUpdateTileMappings(
            r->tiledLayout, r->tileMappings,
            numTiledResourceRegions,
            coords.empty() ? nullptr : coords.data(),
            regions.empty() ? nullptr : regions.data(),
            heapMemH, heapBytes,
            numRanges,
            flagsVec.empty() ? nullptr : flagsVec.data(),
            pHeapStartOffsets, pRangeTileCounts,
            ops)) {
        EpiVk12Log("UpdateTileMappings: invalid range/heap offset (regions=%u ranges=%u heapBytes=0x%llX)",
                   numTiledResourceRegions, numRanges, (unsigned long long)heapBytes);
        return;
    }

    SubmitSparseBindOps(q, r, ops);
    InterlockedIncrement(&q->dev->cntTileUpdates);
}

static void APIENTRY Vk12CopyTileMappings(
    D3D12DDI_HCOMMANDQUEUE hQueue,
    D3D12DDI_HRESOURCE hDstResource,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* pDstRegionStartCoord,
    D3D12DDI_HRESOURCE hSrcResource,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* pSrcRegionStartCoord,
    const D3D12DDI_TILE_REGION_SIZE* pRegionSize,
    D3D12DDI_TILE_MAPPING_FLAGS)
{
    auto* q = static_cast<EpiVk12CommandQueue*>(hQueue.pDrvPrivate);
    auto* dst = static_cast<EpiVk12Resource*>(hDstResource.pDrvPrivate);
    auto* src = static_cast<EpiVk12Resource*>(hSrcResource.pDrvPrivate);
    if (!q || !q->dev || !dst || !src || !dst->isReserved || !src->isReserved ||
        !pDstRegionStartCoord || !pSrcRegionStartCoord || !pRegionSize) {
        return;
    }

    const EpiVk12TileCoord dstCoord = {
        pDstRegionStartCoord->X, pDstRegionStartCoord->Y,
        pDstRegionStartCoord->Z, pDstRegionStartCoord->Subresource
    };
    const EpiVk12TileCoord srcCoord = {
        pSrcRegionStartCoord->X, pSrcRegionStartCoord->Y,
        pSrcRegionStartCoord->Z, pSrcRegionStartCoord->Subresource
    };
    const EpiVk12TileRegion reg = {
        pRegionSize->NumTiles, pRegionSize->UseBox != FALSE,
        pRegionSize->Width, pRegionSize->Height, pRegionSize->Depth
    };

    std::vector<EpiVk12SparseBindOp> ops;
    if (!EpiVk12TranslateCopyTileMappings(
            dst->tiledLayout, dst->tileMappings, dstCoord,
            src->tiledLayout, src->tileMappings, srcCoord,
            reg, ops)) {
        return;
    }

    SubmitSparseBindOps(q, dst, ops);
    InterlockedIncrement(&q->dev->cntTileCopies);
}
