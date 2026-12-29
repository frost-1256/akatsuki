// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - queries and predication.
// Part of epiumd_vk_dev.cpp.

static const uint32_t EPI_VK_TIMESTAMPS = 256u;

static uint32_t QueryClasses(const EpiVkDevice* d, D3D10DDI_QUERY type)
{
    const uint32_t streams = 15u << EpiVkQcStream0;
    uint32_t c = 0;
    switch (type) {
    case D3D10DDI_QUERY_OCCLUSION:
    case D3D10DDI_QUERY_OCCLUSIONPREDICATE:                return 1u << EpiVkQcOcclusion;
    case D3D10DDI_QUERY_PIPELINESTATS:
    case D3D11DDI_QUERY_PIPELINESTATS:                     return d->feats.pipelineStatisticsQuery ? 1u << EpiVkQcPipeline : 0u;
    case D3D10DDI_QUERY_STREAMOUTPUTSTATS:
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0:
    case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0:   c = 1u << EpiVkQcStream0; break;
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM1:
    case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM1:   c = 1u << EpiVkQcStream1; break;
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM2:
    case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM2:   c = 1u << EpiVkQcStream2; break;
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3:
    case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3:   c = 1u << EpiVkQcStream3; break;
    case D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE:           c = streams; break;
    default:                                               break;
    }
    return d->hasXfb ? c : 0u;
}

static SIZE_T APIENTRY VkCalcPrivateQuerySize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATEQUERY*) { return sizeof(EpiVkQuery); }

static void APIENTRY VkCreateQuery(D3D10DDI_HDEVICE hDev, const D3DWDDM2_0DDIARG_CREATEQUERY* c, D3D10DDI_HQUERY h, D3D10DDI_HRTQUERY)
{
    EpiVkQuery* q = new (h.pDrvPrivate) EpiVkQuery();
    q->type = c->Query;
    q->classes = QueryClasses(Dev(hDev), c->Query);
}

// Submits when a class of queries has no free slot left. Not inside a draw.
static void ReserveQuerySlots(EpiVkDevice* d)
{
    for (const EpiVkQueryClassState& c : d->qc) {
        if (!c.active.empty() && c.used >= EPI_VK_QUERY_SLOTS) { SubmitAndWait(d, "queries"); return; }
    }
}

// Changes the set of active queries at this point of the command buffer.
static void SetQueryActive(EpiVkDevice* d, EpiVkQuery* q, bool active)
{
    if (q->active == active) return;
    q->active = active;
    if (!q->classes) return;
    if (q->classes & ~(1u << EpiVkQcOcclusion)) EndRendering(d);
    for (uint32_t c = 0; c < EpiVkQcCount; ++c) {
        if (!(q->classes & (1u << c))) continue;
        std::vector<EpiVkQuery*>& list = d->qc[c].active;
        CloseSegment(d, c);
        if (active) list.push_back(q);
        else list.erase(std::remove(list.begin(), list.end(), q), list.end());
    }
    ReserveQuerySlots(d);
    for (uint32_t c = 0; c < EpiVkQcCount; ++c) {
        if (q->classes & (1u << c)) OpenSegment(d, c);
    }
}

// Results of commands recorded before this point do not go to the query any more.
static void ForgetQuery(EpiVkDevice* d, const EpiVkQuery* q)
{
    for (EpiVkQuerySegment& s : d->segments) std::replace(s.users.begin(), s.users.end(), const_cast<EpiVkQuery*>(q), (EpiVkQuery*)nullptr);
    std::replace(d->timestamps.begin(), d->timestamps.end(), const_cast<EpiVkQuery*>(q), (EpiVkQuery*)nullptr);
}

static void APIENTRY VkDestroyQuery(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (!q) return;
    SetQueryActive(d, q, false);
    ForgetQuery(d, q);
    if (d->predicate == q) { d->predicate = nullptr; d->predicateKnown = true; d->predicateSkips = false; }
    q->~EpiVkQuery();
}

static void APIENTRY VkQueryBegin(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (!q) return;
    SetQueryActive(d, q, false);
    ForgetQuery(d, q);
    memset(q->data, 0, sizeof(q->data));
    memset(q->stream, 0, sizeof(q->stream));
    SetQueryActive(d, q, true);
}

static void APIENTRY VkQueryEnd(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (!q) return;
    SetQueryActive(d, q, false);
    if (q->type == D3D10DDI_QUERY_TIMESTAMP) {
        ForgetQuery(d, q);
        if (d->timestamps.size() >= EPI_VK_TIMESTAMPS) SubmitAndWait(d, "timestamps");
        EndRendering(d);
        if (EnsureCmd(d)) {
            d->vk.CmdWriteTimestamp(d->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, d->timestampPool, (uint32_t)d->timestamps.size());
            d->timestamps.push_back(q);
        }
    }
    q->endSerial = d->cmdRecording ? d->serial : d->lastSubmitted;
    if (d->predicate == q) d->predicateKnown = false;
}

static bool StreamOverflowed(const EpiVkQuery* q)
{
    for (const auto& s : q->stream) {
        if (s[0] < s[1]) return true;
    }
    return false;
}

static void APIENTRY VkQueryGetData(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h, VOID* pData, UINT dataSize, UINT flags)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (!q) return;
    ReapCompletedSlots(d);
    if (q->endSerial > d->completed && !d->deviceLost) {
        if (!(flags & D3D10_DDI_GET_DATA_DO_NOT_FLUSH) && d->cmdRecording && q->endSerial >= d->serial) {
            (void)SubmitAsync(d, "query");
            ReapCompletedSlots(d);
        }
        if (q->endSerial > d->completed && !d->deviceLost) {
            SetError(d, DXGI_DDI_ERR_WASSTILLDRAWING);
            return;
        }
    }
    if (!pData || dataSize == 0) return;

    union {
        BOOL flag;
        uint64_t v[11];
        D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT disjoint;
    } out = {};
    switch (q->type) {
    case D3D10DDI_QUERY_EVENT:
        out.flag = TRUE;
        break;
    case D3D10DDI_QUERY_OCCLUSION:
    case D3D10DDI_QUERY_TIMESTAMP:
    case D3D10DDI_QUERY_PIPELINESTATS:
    case D3D11DDI_QUERY_PIPELINESTATS:
        memcpy(out.v, q->data, sizeof(out.v));
        break;
    case D3D10DDI_QUERY_OCCLUSIONPREDICATE:
        out.flag = q->data[0] != 0;
        break;
    case D3D10DDI_QUERY_TIMESTAMPDISJOINT:
        out.disjoint.Frequency = (UINT64)(1e9 / d->limits.timestampPeriod + 0.5);
        out.disjoint.Disjoint = FALSE;
        break;
    case D3D10DDI_QUERY_STREAMOUTPUTSTATS:
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0:
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM1:
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM2:
    case D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3:
        // Only the stream of the query has counted anything.
        for (const auto& st : q->stream) { out.v[0] += st[0]; out.v[1] += st[1]; }
        break;
    default:
        out.flag = StreamOverflowed(q);
        break;
    }
    memset(pData, 0, dataSize);
    memcpy(pData, &out, std::min<size_t>(dataSize, sizeof(out)));
}

static void APIENTRY VkSetPredication(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h, BOOL value)
{
    EpiVkDevice* d = Dev(hDev);
    d->predicate = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    d->predicateValue = value;
    d->predicateKnown = d->predicate == nullptr;
    d->predicateSkips = false;
}

// True when draws, dispatches, clears and copies have no effect now.
static bool PredicateSkips(EpiVkDevice* d)
{
    if (d->predicateKnown) return d->predicateSkips;
    const EpiVkQuery* q = d->predicate;
    ReapCompletedSlots(d);
    if (q->endSerial > d->completed) EnsureSerialDone(d, q->endSerial, "predicate");
    const bool result = q->type == D3D10DDI_QUERY_OCCLUSIONPREDICATE ? q->data[0] != 0 : StreamOverflowed(q);
    d->predicateSkips = result == (d->predicateValue != FALSE);
    d->predicateKnown = true;
    return d->predicateSkips;
}
