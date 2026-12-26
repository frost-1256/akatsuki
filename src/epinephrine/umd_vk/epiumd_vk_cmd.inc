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
    EpiVkLog("submit latency n=%u p50<%u p95<%u p99<%u p999<%u max=%u us, >50ms=%u, stale reads=%ld", l.count,
             LatencyPercentile(l, 500), LatencyPercentile(l, 950), LatencyPercentile(l, 990), LatencyPercentile(l, 999),
             l.maxUs, l.over50Ms, d->cntStale);
}

static void CountLatency(EpiVkDevice* d, uint64_t us)
{
    EpiVkLatency& l = d->latency;
    uint32_t i = 0;
    while (i + 1u < EpiVkLatency::c_Buckets && us >= EpiVkLatency::c_EdgeUs[i]) ++i;
    ++l.bucket[i];
    ++l.count;
    l.maxUs = std::max(l.maxUs, (uint32_t)std::min<uint64_t>(us, 0xFFFFFFFFu));
    if (us >= 50000u) {
        ++l.over50Ms;
        EpiVkLog("SlowSubmit #%ld %llums draws=%ld clears=%ld copies=%ld passes=%ld", d->cntSubmits,
                 (unsigned long long)(us / 1000u), d->cntDraws, d->cntClears, d->cntCopies, d->cntPasses);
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
    EpiVkLog("%s failed: %d after %llums, GPU %s -> DEVICE_REMOVED", where, (int)vr, (unsigned long long)(us / 1000u),
             gpuPending ? "may still be busy (nothing is freed until its fence completes)" : "idle");
    d->deviceLost = true;
    if (gpuPending) {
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

// True when no GPU work can refer to the device's objects any more. A fence that completes late makes the rest
// of the teardown normal again.
static bool GpuIdle(EpiVkDevice* d, uint64_t timeoutNs)
{
    if (!d->gpuPending) return true;
    if (d->vk.WaitForFences(d->dev, 1, &d->fence, VK_TRUE, timeoutNs) != VK_SUCCESS) return false;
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

// Destroys an object as soon as the command buffer under construction cannot use it any more.
template <typename T> static void Discard(EpiVkDevice* d, VkObjectType type, T& handle, uint64_t bytes = 0)
{
    if (handle == VK_NULL_HANDLE) return;
    const uint64_t h = reinterpret_cast<uint64_t>(handle);
    handle = VK_NULL_HANDLE;
    if (!d->cmdRecording) { DestroyObject(d, type, h); return; }
    d->trash.push_back({ type, h });
    d->trashBytes += bytes;
}

static void EmptyTrash(EpiVkDevice* d)
{
    for (const EpiVkTrash& t : d->trash) DestroyObject(d, t.type, t.handle);
    d->trash.clear();
    d->trashBytes = 0;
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

// ---- Command buffer ----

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
}

// Everything recorded so far happens before everything that follows.
static void Barrier(EpiVkDevice* d)
{
    EndRendering(d);
    if (!EnsureCmd(d)) return;
    EmitBarrier(d, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    ++d->epoch;
}

// Ends, submits and waits for the current command buffer.
static bool SubmitCmd(EpiVkDevice* d, const char* where)
{
    VkResult vr = d->vk.EndCommandBuffer(d->cmd);
    d->cmdRecording = false;
    if (vr != VK_SUCCESS) { LoseDevice(d, where, vr, 0, false); return false; }
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &d->cmd;
    d->vk.ResetFences(d->dev, 1, &d->fence);
    const uint64_t t0 = NowUs();
    vr = d->vk.QueueSubmit(d->queue, 1, &si, d->fence);
    // A failed submit may have queued a part of the command buffer, without a fence.
    if (vr != VK_SUCCESS) { LoseDevice(d, where, vr, NowUs() - t0, true); return false; }
    vr = d->vk.WaitForFences(d->dev, 1, &d->fence, VK_TRUE, EPI_VK_WAIT_NS);
    const uint64_t us = NowUs() - t0;
    if (vr != VK_SUCCESS) {
        // Any non-VK_SUCCESS wait (including a fast VK_ERROR_DEVICE_LOST before GPU completion) leaves
        // completion unconfirmed, so retain objects until GpuIdle() confirms the fence or teardown exits.
        LoseDevice(d, where, vr, us, true);
        return false;
    }
    ++d->cntSubmits;
    CountLatency(d, us);
    return true;
}

// Runs what has been recorded. Afterwards the GPU is idle as far as this device is concerned, and all of its writes are
// visible to the CPU.
static void SubmitAndWait(EpiVkDevice* d, const char* where)
{
    if (d->deviceLost) {
        // Every DDI that destroys an object comes here first.
        (void)GpuIdle(d, 0);
        return;
    }
    if (!d->cmdRecording) return;
    EndRendering(d);
    for (uint32_t c = EpiVkQcPipeline; c < EpiVkQcCount; ++c) CloseSegment(d, c);
    EmitBarrier(d, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
    if (!SubmitCmd(d, where)) return;

    d->completed = d->serial++;
    ++d->epoch;
    HarvestQueries(d);
    EmptyTrash(d);
    d->vk.ResetCommandPool(d->dev, d->cmdPool, 0);
    for (uint32_t i = 0; i < d->descPools.size() && i <= d->descPool; ++i) d->vk.ResetDescriptorPool(d->dev, d->descPools[i], 0);
    d->descPool = 0;
    d->ringPos = 0;
}

// ---- Hazards ----

static void Touch(EpiVkDevice* d, EpiVkResBody& b, bool write)
{
    EpiVkMarkUse(b.use, d->epoch, write);
    b.lastUse = d->serial;
    if (write) b.lastWrite = d->serial;
    if (b.img == VK_NULL_HANDLE) b.store.s.lastUse = d->serial;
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
