// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - command buffer, render pass, memory barriers, queries, submit.
// Part of epiumd_vk_dev.cpp.

static const uint64_t EPI_VK_WAIT_NS = 5000000000ULL;
static const uint64_t EPI_VK_TRASH_BYTES = 64ULL << 20;   // submit when destroyed objects hold more memory than this
static const uint32_t EPI_VK_QUERY_SLOTS = 512u;          // per class and command buffer

static uint64_t NowUs()
{
    static LARGE_INTEGER s_Freq = {};
    if (s_Freq.QuadPart == 0) QueryPerformanceFrequency(&s_Freq);
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart / s_Freq.QuadPart) * 1000000ULL +
           (uint64_t)(now.QuadPart % s_Freq.QuadPart) * 1000000ULL / (uint64_t)s_Freq.QuadPart;
}

static void SetError(EpiVkDevice* d, HRESULT hr)
{
    if (hr != DXGI_DDI_ERR_WASSTILLDRAWING) EpiVkLog("SetError hr=0x%08X", (UINT)hr);
    if (d->um) d->um->pfnSetErrorCb(d->hRtCoreLayer, hr);
}

// ---- Submit latency ----

// Upper edge of the bucket that holds the given share of the submits, in microseconds
static uint32_t LatencyPercentile(const EpiVkLatency& l, uint32_t perMille)
{
    const uint64_t want = ((uint64_t)l.count * perMille + 999u) / 1000u;
    uint64_t seen = 0;
    for (uint32_t i = 0; i + 1u < EpiVkLatency::c_Buckets; ++i) {
        seen += l.bucket[i];
        if (seen >= want) return EpiVkLatency::c_EdgeUs[i];
    }
    return l.maxUs;
}

static void LogLatency(EpiVkDevice* d)
{
    const EpiVkLatency& l = d->latency;
    if (l.count == 0) return;
    EpiVkLogVerbose("submit latency n=%u p50<%u p95<%u p99<%u p999<%u max=%u us, >50ms=%u, stale reads=%ld", l.count,
             LatencyPercentile(l, 500), LatencyPercentile(l, 950), LatencyPercentile(l, 990), LatencyPercentile(l, 999),
             l.maxUs, l.over50Ms, d->cntStale);
}

static void CountLatency(EpiVkDevice* d, uint64_t us, const char* where, uint64_t serial)
{
    EpiVkLatency& l = d->latency;
    uint32_t i = 0;
    while (i + 1u < EpiVkLatency::c_Buckets && us >= EpiVkLatency::c_EdgeUs[i]) ++i;
    ++l.bucket[i];
    ++l.count;
    l.maxUs = std::max(l.maxUs, (uint32_t)std::min<uint64_t>(us, 0xFFFFFFFFu));
    if (us >= 50000u) {
        ++l.over50Ms;
        EpiVkLog("SlowSubmit #%ld %llums at %s (serial %llu of %llu) draws=%ld clears=%ld copies=%ld passes=%ld", d->cntSubmits,
                 (unsigned long long)(us / 1000u), where, (unsigned long long)serial, (unsigned long long)d->lastSubmitted, d->cntDraws, d->cntClears, d->cntCopies, d->cntPasses);
    }
    const ULONGLONG tick = GetTickCount64();
    if (tick - d->latencyLogged >= 60000u) {
        d->latencyLogged = tick;
        LogLatency(d);
    }
}

// ---- Device loss ----

template <typename Fn> struct EpiVkNop;
template <typename R, typename... A> struct EpiVkNop<R(VKAPI_PTR*)(A...)> {
    static R VKAPI_CALL Call(A...) { return R(); }
};

static void LoseDevice(EpiVkDevice* d, const char* where, VkResult vr, uint64_t us, bool gpuPending)
{
    bool stillBusy = gpuPending;
    for (uint32_t i = 0; i < d->slotCount; ++i) {
        if (d->slots[i].inFlight) { stillBusy = true; break; }
    }
    EpiVkLog("%s failed: %d after %llums, GPU %s -> DEVICE_REMOVED", where, (int)vr, (unsigned long long)(us / 1000u),
             stillBusy ? "may still be busy (nothing is freed until its fence completes)" : "idle");
    d->deviceLost = true;
    d->pipeStore.DeviceLost(GetTickCount64());
    if (stillBusy && !d->gpuPending) {
        d->gpuPending = true;
        d->vkLive = d->vk;
#define X(name) d->vk.name = &EpiVkNop<PFN_vk##name>::Call;
        EPI_VK_DESTROY_FUNCS(X)
#undef X
        d->vk.DestroyInstance = &EpiVkNop<PFN_vkDestroyInstance>::Call;
    }
    EpiVkProbeForget(&g_ProbeState, d->probeWord);   // the next adapter tests the GPU again
    if (d->ready) SetError(d, D3DDDIERR_DEVICEREMOVED);
}

// True when no GPU work can refer to the device's objects any more. Fences that complete late make the rest
// of the teardown normal again.
static bool GpuIdle(EpiVkDevice* d, uint64_t timeoutNs)
{
    if (!d->gpuPending) return true;
    for (uint32_t i = 0; i < d->slotCount; ++i) {
        EpiVkFrameSlot& s = d->slots[i];
        if (!s.inFlight || !s.fence) continue;
        if (d->vk.WaitForFences(d->dev, 1, &s.fence, VK_TRUE, timeoutNs) != VK_SUCCESS) return false;
        s.inFlight = false;
    }
    EpiVkLog("lost device: the GPU has finished, objects are freed again");
    d->vk = d->vkLive;
    d->gpuPending = false;
    return true;
}

// ---- Deferred destruction ----

static void DestroyObject(EpiVkDevice* d, VkObjectType type, uint64_t h)
{
    switch (type) {
    case VK_OBJECT_TYPE_BUFFER:                d->vk.DestroyBuffer(d->dev, reinterpret_cast<VkBuffer>(h), nullptr); break;
    case VK_OBJECT_TYPE_BUFFER_VIEW:           d->vk.DestroyBufferView(d->dev, reinterpret_cast<VkBufferView>(h), nullptr); break;
    case VK_OBJECT_TYPE_IMAGE:                 d->vk.DestroyImage(d->dev, reinterpret_cast<VkImage>(h), nullptr); break;
    case VK_OBJECT_TYPE_IMAGE_VIEW:            d->vk.DestroyImageView(d->dev, reinterpret_cast<VkImageView>(h), nullptr); break;
    case VK_OBJECT_TYPE_DEVICE_MEMORY:         d->vk.FreeMemory(d->dev, reinterpret_cast<VkDeviceMemory>(h), nullptr); break;
    case VK_OBJECT_TYPE_SAMPLER:               d->vk.DestroySampler(d->dev, reinterpret_cast<VkSampler>(h), nullptr); break;
    case VK_OBJECT_TYPE_SHADER_MODULE:         d->vk.DestroyShaderModule(d->dev, reinterpret_cast<VkShaderModule>(h), nullptr); break;
    case VK_OBJECT_TYPE_PIPELINE:              d->vk.DestroyPipeline(d->dev, reinterpret_cast<VkPipeline>(h), nullptr); break;
    case VK_OBJECT_TYPE_PIPELINE_LAYOUT:       d->vk.DestroyPipelineLayout(d->dev, reinterpret_cast<VkPipelineLayout>(h), nullptr); break;
    case VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT: d->vk.DestroyDescriptorSetLayout(d->dev, reinterpret_cast<VkDescriptorSetLayout>(h), nullptr); break;
    default:                                   break;
    }
}

static uint32_t LatestInFlightSlot(const EpiVkDevice* d)
{
    uint32_t best = EPI_VK_NO_SLICE;
    uint64_t bestSerial = 0;
    for (uint32_t i = 0; i < d->slotCount; ++i) {
        if (d->slots[i].inFlight && d->slots[i].serial > bestSerial) {
            bestSerial = d->slots[i].serial;
            best = i;
        }
    }
    return best;
}

static uint32_t OldestInFlightSlot(const EpiVkDevice* d)
{
    uint32_t best = EPI_VK_NO_SLICE;
    uint64_t bestSerial = UINT64_MAX;
    for (uint32_t i = 0; i < d->slotCount; ++i) {
        if (d->slots[i].inFlight && d->slots[i].serial < bestSerial) {
            bestSerial = d->slots[i].serial;
            best = i;
        }
    }
    return best;
}

static void EmptySlotTrash(EpiVkDevice* d, EpiVkFrameSlot& s);

// ---- Sub-allocator bridge ----

struct EpiVkMemBackend {
    EpiVkDevice* d;
    bool AllocMemory(uint32_t memTypeIndex, uint64_t bytes, bool hostMap, uint64_t* memOut, uint8_t** mapOut)
    {
        *memOut = 0;
        *mapOut = nullptr;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = bytes;
        mai.memoryTypeIndex = memTypeIndex;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkResult vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &mem);
        if (vr != VK_SUCCESS || mem == VK_NULL_HANDLE) return false;
        void* map = nullptr;
        if (hostMap) {
            vr = d->vk.MapMemory(d->dev, mem, 0, VK_WHOLE_SIZE, 0, &map);
            if (vr != VK_SUCCESS || !map) {
                d->vk.FreeMemory(d->dev, mem, nullptr);
                return false;
            }
        }
        *memOut = reinterpret_cast<uint64_t>(mem);
        *mapOut = static_cast<uint8_t*>(map);
        return true;
    }
    void FreeMemory(uint64_t memHandle, bool mapped)
    {
        if (!memHandle || d->gpuPending) return;
        VkDeviceMemory mem = reinterpret_cast<VkDeviceMemory>(memHandle);
        if (mapped) d->vk.UnmapMemory(d->dev, mem);
        d->vk.FreeMemory(d->dev, mem, nullptr);
    }
};

static EpiVkSubAlloc AllocSubAlloc(EpiVkDevice* d, const VkMemoryRequirements& mr, uint32_t memTypeIndex,
                                   EpiVkMemClass memClass, bool hostMap, bool forceDedicated = false)
{
    EpiVkMemBackend backend = { d };
    return d->memPool.Alloc(backend, mr.size, mr.alignment, memTypeIndex, memClass, hostMap, forceDedicated);
}

static void FreeSubAlloc(EpiVkDevice* d, const EpiVkSubAlloc& alloc)
{
    if (!alloc.Valid() || d->gpuPending) return;
    EpiVkMemBackend backend = { d };
    d->memPool.Free(backend, alloc);
}

static void DestroySubAllocator(EpiVkDevice* d)
{
    if (d->gpuPending) return;
    EpiVkMemBackend backend = { d };
    d->memPool.Destroy(backend);
}

static void EmptySlotTrash(EpiVkDevice* d, EpiVkFrameSlot& s)
{
    for (const EpiVkTrash& t : s.trash) DestroyObject(d, t.type, t.handle);
    s.trash.clear();
    if (!d->gpuPending) {
        EpiVkMemBackend backend = { d };
        for (const EpiVkSubAlloc& a : s.trashMem) d->memPool.Free(backend, a);
    }
    s.trashMem.clear();
    s.trashBytes = 0;
}

static void EmptyAllTrash(EpiVkDevice* d)
{
    for (uint32_t i = 0; i < d->slotCount; ++i) EmptySlotTrash(d, d->slots[i]);
}

// Destroys an object as soon as neither the command buffer under construction nor any in-flight GPU work can use it.
template <typename T> static void Discard(EpiVkDevice* d, VkObjectType type, T& handle, uint64_t bytes = 0)
{
    if (handle == VK_NULL_HANDLE) return;
    const uint64_t h = reinterpret_cast<uint64_t>(handle);
    handle = VK_NULL_HANDLE;
    if (d->cmdRecording) {
        EpiVkFrameSlot& s = d->slots[d->curSlot];
        s.trash.push_back({ type, h });
        s.trashBytes += bytes;
        return;
    }
    const uint32_t latest = LatestInFlightSlot(d);
    if (latest != EPI_VK_NO_SLICE) {
        EpiVkFrameSlot& s = d->slots[latest];
        s.trash.push_back({ type, h });
        s.trashBytes += bytes;
        return;
    }
    DestroyObject(d, type, h);
}

static void DiscardSubAlloc(EpiVkDevice* d, EpiVkSubAlloc& alloc, uint64_t bytes = 0)
{
    if (!alloc.Valid()) return;
    const EpiVkSubAlloc copy = alloc;
    alloc = EpiVkSubAlloc();
    const uint64_t trackBytes = bytes ? bytes : copy.size;
    if (d->cmdRecording) {
        EpiVkFrameSlot& s = d->slots[d->curSlot];
        s.trashMem.push_back(copy);
        s.trashBytes += trackBytes;
        return;
    }
    const uint32_t latest = LatestInFlightSlot(d);
    if (latest != EPI_VK_NO_SLICE) {
        EpiVkFrameSlot& s = d->slots[latest];
        s.trashMem.push_back(copy);
        s.trashBytes += trackBytes;
        return;
    }
    FreeSubAlloc(d, copy);
}

// ---- Query segments ----

static void CloseSegment(EpiVkDevice* d, uint32_t cls)
{
    EpiVkQueryClassState& q = d->qc[cls];
    if (q.open < 0) return;
    if (cls >= EpiVkQcStream0) d->vk.CmdEndQueryIndexedEXT(d->cmd, q.pool, (uint32_t)q.open, cls - EpiVkQcStream0);
    else d->vk.CmdEndQuery(d->cmd, q.pool, (uint32_t)q.open);
    d->segments.push_back({ cls, (uint32_t)q.open, q.active });
    q.open = -1;
}

// Occlusion segments lie inside a render pass, all others outside.
static void OpenSegment(EpiVkDevice* d, uint32_t cls)
{
    EpiVkQueryClassState& q = d->qc[cls];
    if (q.open >= 0 || q.active.empty() || !d->cmdRecording || q.used >= EPI_VK_QUERY_SLOTS) return;
    if (d->inRendering != (cls == EpiVkQcOcclusion)) return;
    if (q.pool == VK_NULL_HANDLE) {
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = cls == EpiVkQcOcclusion ? VK_QUERY_TYPE_OCCLUSION
                     : cls == EpiVkQcPipeline ? VK_QUERY_TYPE_PIPELINE_STATISTICS : VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;
        qi.queryCount = EPI_VK_QUERY_SLOTS;
        qi.pipelineStatistics = cls == EpiVkQcPipeline ? 0x7FFu : 0u;   // the bits are in the order of the D3D11 data
        if (d->vk.CreateQueryPool(d->dev, &qi, nullptr, &q.pool) != VK_SUCCESS) return;
        d->vk.ResetQueryPool(d->dev, q.pool, 0, EPI_VK_QUERY_SLOTS);
    }
    q.open = (int32_t)q.used++;
    if (cls >= EpiVkQcStream0) {
        d->vk.CmdBeginQueryIndexedEXT(d->cmd, q.pool, (uint32_t)q.open, 0, cls - EpiVkQcStream0);
    } else {
        d->vk.CmdBeginQuery(d->cmd, q.pool, (uint32_t)q.open, cls == EpiVkQcOcclusion ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    }
}

static void HarvestQueries(EpiVkDevice* d)
{
    for (const EpiVkQuerySegment& s : d->segments) {
        uint64_t v[11] = {};
        if (d->vk.GetQueryPoolResults(d->dev, d->qc[s.cls].pool, s.slot, 1, sizeof(v), v, sizeof(v),
                                      VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) continue;
        for (EpiVkQuery* q : s.users) {
            if (!q) continue;
            if (s.cls >= EpiVkQcStream0) {
                q->stream[s.cls - EpiVkQcStream0][0] += v[0];
                q->stream[s.cls - EpiVkQcStream0][1] += v[1];
            } else {
                const uint32_t n = s.cls == EpiVkQcPipeline ? 11u : 1u;
                for (uint32_t i = 0; i < n; ++i) q->data[i] += v[i];
            }
        }
    }
    d->segments.clear();
    for (EpiVkQueryClassState& q : d->qc) {
        if (q.used) d->vk.ResetQueryPool(d->dev, q.pool, 0, q.used);
        q.used = 0;
    }
    for (size_t i = 0; i < d->timestamps.size(); ++i) {
        uint64_t t = 0;
        if (d->timestamps[i] && d->vk.GetQueryPoolResults(d->dev, d->timestampPool, (uint32_t)i, 1, sizeof(t), &t, sizeof(t),
                                                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) d->timestamps[i]->data[0] = t;
    }
    if (!d->timestamps.empty()) d->vk.ResetQueryPool(d->dev, d->timestampPool, 0, (uint32_t)d->timestamps.size());
    d->timestamps.clear();
}

// ---- Command buffer & multi-slot async submission ----

static void RetireSlot(EpiVkDevice* d, EpiVkFrameSlot& s)
{
    s.inFlight = false;
    if (s.serial > d->completed) d->completed = s.serial;
    EmptySlotTrash(d, s);
    d->vk.ResetCommandPool(d->dev, s.cmdPool, 0);
    for (uint32_t i = 0; i < s.descPools.size() && i <= s.descPool; ++i) d->vk.ResetDescriptorPool(d->dev, s.descPools[i], 0);
    s.descPool = 0;
    s.ringPos = 0;
}

// Non-blocking poll: retires all already-completed slots in FIFO serial order.
static void ReapCompletedSlots(EpiVkDevice* d)
{
    if (d->deviceLost) { (void)GpuIdle(d, 0); return; }
    for (;;) {
        const uint32_t idx = OldestInFlightSlot(d);
        if (idx == EPI_VK_NO_SLICE) break;
        EpiVkFrameSlot& s = d->slots[idx];
        const VkResult vr = d->vk.WaitForFences(d->dev, 1, &s.fence, VK_TRUE, 0);
        if (vr == VK_TIMEOUT) break;
        if (vr != VK_SUCCESS) { LoseDevice(d, "poll fence", vr, NowUs() - s.submitUs, true); break; }
        RetireSlot(d, s);
    }
}

static bool WaitOneSlot(EpiVkDevice* d, EpiVkFrameSlot& s, const char* where)
{
    VkResult vr = d->vk.WaitForFences(d->dev, 1, &s.fence, VK_TRUE, 0);
    if (vr == VK_TIMEOUT) {
        const uint64_t waitStart = NowUs();
        vr = d->vk.WaitForFences(d->dev, 1, &s.fence, VK_TRUE, EPI_VK_WAIT_NS);
        const uint64_t waitUs = NowUs() - waitStart;
        if (vr != VK_SUCCESS) {
            LoseDevice(d, where, vr, waitUs, true);
            return false;
        }
        CountLatency(d, waitUs, where, s.serial);
    } else if (vr != VK_SUCCESS) {
        LoseDevice(d, where, vr, 0, true);
        return false;
    }
    RetireSlot(d, s);
    return true;
}

// Waits for a specific in-flight slot and retires all older slots up through it.
static bool WaitSlot(EpiVkDevice* d, uint32_t idx, const char* where)
{
    if (d->deviceLost) { (void)GpuIdle(d, 0); return false; }
    EpiVkFrameSlot& target = d->slots[idx];
    if (!target.inFlight) return true;
    const uint64_t targetSerial = target.serial;
    for (;;) {
        const uint32_t oldest = OldestInFlightSlot(d);
        if (oldest == EPI_VK_NO_SLICE || d->slots[oldest].serial > targetSerial) break;
        if (!WaitOneSlot(d, d->slots[oldest], where)) return false;
    }
    return true;
}

static bool WaitForSerial(EpiVkDevice* d, uint64_t targetSerial, const char* where)
{
    if (d->deviceLost) { (void)GpuIdle(d, 0); return false; }
    if (targetSerial == 0 || targetSerial <= d->completed) return true;
    for (;;) {
        const uint32_t oldest = OldestInFlightSlot(d);
        if (oldest == EPI_VK_NO_SLICE || d->slots[oldest].serial > targetSerial) break;
        if (!WaitOneSlot(d, d->slots[oldest], where)) return false;
    }
    return true;
}

static void EmitBarrier(EpiVkDevice* d, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
{
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = dstAccess;
    d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, dstStage, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Starts recording if necessary. False only when the device is lost.
static bool EnsureCmd(EpiVkDevice* d)
{
    if (d->cmdRecording) return true;
    if (d->deviceLost) return false;
    EpiVkFrameSlot& s = d->slots[d->curSlot];
    if (s.inFlight && !WaitSlot(d, d->curSlot, "slot reuse")) return false;
    d->cmd = s.cmd;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const VkResult vr = d->vk.BeginCommandBuffer(d->cmd, &bi);
    if (vr != VK_SUCCESS) { LoseDevice(d, "vkBeginCommandBuffer", vr, 0, false); return false; }
    d->cmdRecording = true;
    d->dirty = EpiVkDirtyAll;
    d->boundPipe = d->boundCompute = nullptr;
    // What earlier command buffers (also of other processes) have written
    EmitBarrier(d, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    for (uint32_t c = EpiVkQcPipeline; c < EpiVkQcCount; ++c) OpenSegment(d, c);
    return true;
}

static void EndRendering(EpiVkDevice* d)
{
    if (!d->inRendering) return;
    CloseSegment(d, EpiVkQcOcclusion);
    d->vk.CmdEndRendering(d->cmd);
    d->inRendering = false;
    d->passMsrtssSamples = 0;
}

// Everything recorded so far happens before everything that follows.
static void Barrier(EpiVkDevice* d)
{
    EndRendering(d);
    if (!EnsureCmd(d)) return;
    EmitBarrier(d, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    ++d->epoch;
}

// Submits the current command buffer without waiting for its fence, unless query pools need immediate harvesting.
static bool SubmitAsync(EpiVkDevice* d, const char* where)
{
    if (d->deviceLost) { (void)GpuIdle(d, 0); return false; }
    if (!d->cmdRecording) { ReapCompletedSlots(d); return true; }
    EndRendering(d);
    for (uint32_t c = EpiVkQcPipeline; c < EpiVkQcCount; ++c) CloseSegment(d, c);
    EmitBarrier(d, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);

    const uint32_t idx = d->curSlot;
    EpiVkFrameSlot& s = d->slots[idx];
    VkResult vr = d->vk.EndCommandBuffer(s.cmd);
    d->cmdRecording = false;
    if (vr != VK_SUCCESS) { LoseDevice(d, where, vr, 0, false); return false; }

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.cmd;
    vr = d->vk.ResetFences(d->dev, 1, &s.fence);
    if (vr != VK_SUCCESS) { LoseDevice(d, "vkResetFences", vr, 0, false); return false; }   // nothing was submitted
    const uint64_t t0 = NowUs();
    vr = d->vk.QueueSubmit(d->queue, 1, &si, s.fence);
    if (vr != VK_SUCCESS) {
        // A failed submit may still have queued part of the command buffer.
        s.inFlight = true;
        LoseDevice(d, where, vr, NowUs() - t0, true);
        return false;
    }

    s.serial = d->serial++;
    s.submitUs = t0;
    s.inFlight = true;
    d->lastSubmitted = s.serial;
    ++d->cntSubmits;
    ++d->epoch;
    d->curSlot = (idx + 1u) % d->slotCount;
    d->cmd = d->slots[d->curSlot].cmd;
    d->pipeStore.Tick(GetTickCount64());

    const bool hasQueries = !d->segments.empty() || !d->timestamps.empty();
    if (hasQueries) {
        if (!WaitSlot(d, idx, where)) return false;
        HarvestQueries(d);
    } else {
        ReapCompletedSlots(d);
    }
    return true;
}

// Ensures all GPU work up through `targetSerial` has finished and been retired.
static void EnsureSerialDone(EpiVkDevice* d, uint64_t targetSerial, const char* where)
{
    if (d->deviceLost) { (void)GpuIdle(d, 0); return; }
    if (targetSerial == 0) return;
    ReapCompletedSlots(d);
    if (targetSerial <= d->completed) return;
    if (d->cmdRecording && targetSerial >= d->serial) {
        if (!SubmitAsync(d, where)) return;
    }
    (void)WaitForSerial(d, targetSerial, where);
}

// Runs what has been recorded and waits for all in-flight command buffers. Afterwards the GPU is idle as far as this
// device is concerned, and all of its writes are visible to the CPU.
static void SubmitAndWait(EpiVkDevice* d, const char* where)
{
    if (d->deviceLost) {
        (void)GpuIdle(d, 0);
        return;
    }
    if (d->cmdRecording) {
        if (!SubmitAsync(d, where)) return;
    }
    (void)WaitForSerial(d, d->lastSubmitted, where);
}

// ---- Hazards ----

static void Touch(EpiVkDevice* d, EpiVkResBody& b, bool write)
{
    EpiVkMarkUse(b.use, d->epoch, write);
    b.lastUse = d->serial;
    if (write) b.lastWrite = d->serial;
    if (b.img == VK_NULL_HANDLE) {
        b.store.s.lastUse = d->serial;
        if (b.store.s.cur < b.store.sliceUse.size()) b.store.sliceUse[b.store.s.cur] = d->serial;
    }
}

// Prepares a copy, blit, clear or similar command outside a render pass: `dst` is written and `src` read.
static bool BeginTransfer(EpiVkDevice* d, EpiVkUse* dst, EpiVkUse* src)
{
    EndRendering(d);
    if (!EnsureCmd(d)) return false;
    if ((dst && EpiVkNeedsBarrier(*dst, d->epoch, true)) || (src && EpiVkNeedsBarrier(*src, d->epoch, false))) Barrier(d);
    if (dst) EpiVkMarkUse(*dst, d->epoch, true);
    if (src) EpiVkMarkUse(*src, d->epoch, false);
    return d->cmdRecording;
}
