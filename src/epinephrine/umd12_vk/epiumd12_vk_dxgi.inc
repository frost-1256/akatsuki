// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD - DXGI base DDI table (DXGI1_4 / DXGI1_5).
// Included by epiumd12_vk_dev.cpp.

static HRESULT APIENTRY Vk12DxgiNotImpl() { return E_NOTIMPL; }
static HRESULT APIENTRY Vk12DxgiOk() { return S_OK; }

static HRESULT APIENTRY Vk12DxgiPresent(DXGI_DDI_ARG_PRESENT* p)
{
    if (!p) return E_INVALIDARG;
    auto* d = reinterpret_cast<EpiVk12Device*>(p->hDevice);
    if (d && d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (d && d->vk.DeviceWaitIdle) (void)d->vk.DeviceWaitIdle(d->dev);
    if (d) InterlockedIncrement(&d->cntPresents);
    return S_OK;
}

static HRESULT APIENTRY Vk12DxgiPresent1(DXGI_DDI_ARG_PRESENT1* p)
{
    if (!p) return E_INVALIDARG;
    p->BackBufferMultiplicity = 1;
    auto* d = reinterpret_cast<EpiVk12Device*>(p->hDevice);
    if (d && d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (d && d->vk.DeviceWaitIdle) (void)d->vk.DeviceWaitIdle(d->dev);
    if (d) InterlockedIncrement(&d->cntPresents);
    return S_OK;
}

static HRESULT APIENTRY Vk12DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* p)
{
    if (!p) return E_INVALIDARG;
    auto* d = reinterpret_cast<EpiVk12Device*>(p->hDevice);
    auto* r = reinterpret_cast<EpiVk12Resource*>(p->hResource);
    if (!d || !r || !r->hAlloc || !d->kt || !d->kt->pfnSetDisplayModeCb) return S_OK;
    D3DDDICB_SETDISPLAYMODE a = {};
    a.hPrimaryAllocation = r->hAlloc;
    return d->kt->pfnSetDisplayModeCb(d->hRtDevice.handle, &a);
}

static HRESULT APIENTRY Vk12DxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE* p)
{
    if (!p) return E_INVALIDARG;
    auto* d = reinterpret_cast<EpiVk12Device*>(p->hDevice);
    if (d && d->vk.DeviceWaitIdle) (void)d->vk.DeviceWaitIdle(d->dev);
    return (d && d->deviceLost) ? D3DDDIERR_DEVICEREMOVED : S_OK;
}

static HRESULT APIENTRY Vk12DxgiQueryResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY* p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; i < p->Resources; ++i) p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY Vk12DxgiReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES* p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; p->pDiscarded && i < p->Resources; ++i) p->pDiscarded[i] = FALSE;
    return S_OK;
}

static HRESULT APIENTRY Vk12DxgiReclaimResources1(DXGI_DDI_ARG_RECLAIMRESOURCES1* p)
{
    if (!p) return E_INVALIDARG;
    for (UINT i = 0; p->pResults && i < p->Resources; ++i) p->pResults[i] = D3DDDI_RECLAIM_RESULT_OK;
    return S_OK;
}

static HRESULT FillDxgiDDITable(void* pTable, SIZE_T tableSize)
{
    if (!pTable || tableSize < sizeof(DXGI1_4_DDI_BASE_FUNCTIONS)) return E_INVALIDARG;
    const size_t nSlots = tableSize / sizeof(void*);
    void** slots = static_cast<void**>(pTable);
    for (size_t i = 0; i < nSlots; ++i) slots[i] = reinterpret_cast<void*>(&Vk12DxgiNotImpl);

    auto* f = static_cast<DXGI1_4_DDI_BASE_FUNCTIONS*>(pTable);
    f->pfnPresent = Vk12DxgiPresent;
    f->pfnPresent1 = Vk12DxgiPresent1;
    f->pfnSetDisplayMode = Vk12DxgiSetDisplayMode;
    f->pfnSetResourcePriority = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_SETRESOURCEPRIORITY*)>(&Vk12DxgiOk);
    f->pfnQueryResourceResidency = Vk12DxgiQueryResidency;
    f->pfnRotateResourceIdentities = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES*)>(&Vk12DxgiOk);
    f->pfnBlt = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_BLT*)>(&Vk12DxgiOk);
    f->pfnBlt1 = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_BLT1*)>(&Vk12DxgiOk);
    f->pfnResolveSharedResource = Vk12DxgiResolveShared;
    f->pfnOfferResources = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_OFFERRESOURCES*)>(&Vk12DxgiOk);
    f->pfnReclaimResources = Vk12DxgiReclaimResources;
    f->pfnTrimResidencySet = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_TRIMRESIDENCYSET*)>(&Vk12DxgiOk);

    if (tableSize >= sizeof(DXGI1_5_DDI_BASE_FUNCTIONS)) {
        auto* f5 = static_cast<DXGI1_5_DDI_BASE_FUNCTIONS*>(pTable);
        f5->pfnReclaimResources1 = Vk12DxgiReclaimResources1;
    }
    return S_OK;
}
