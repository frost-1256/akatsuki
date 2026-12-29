// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// ---- device / context (RosKmdDevice.cpp, RosKmdContext.cpp) ----

NTSTATUS APIENTRY EpiWddmCreateDevice(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEDEVICE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiCreateDevice);
    EPI_WDDM_DEVICE* d = static_cast<EPI_WDDM_DEVICE*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), EPI_WDDM_TAG));
    if (d == NULL) { EpiFail(W, EpiDdiCreateDevice, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
    d->Magic = EPI_DEV_MAGIC;
    d->W = W;
    d->hRtDevice = p->hDevice;
    d->Flags = p->Flags;
    d->ProcessId = static_cast<ULONG>(reinterpret_cast<ULONG_PTR>(PsGetCurrentProcessId()));
    p->hDevice = d;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyDevice(IN_CONST_HANDLE hDevice)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(d->W, EpiDdiDestroyDevice);
    d->Magic = 0;
    ExFreePoolWithTag(d, EPI_WDDM_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmCreateContext(IN_CONST_HANDLE hDevice, INOUT_PDXGKARG_CREATECONTEXT p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = d->W;
    EpiDdi(W, EpiDdiCreateContext);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { EpiFail(W, EpiDdiCreateContext, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
    EPI_WDDM_CONTEXT* c = static_cast<EPI_WDDM_CONTEXT*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), EPI_WDDM_TAG));
    if (c == NULL) { EpiFail(W, EpiDdiCreateContext, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
    c->Magic = EPI_CTX_MAGIC;
    c->Dev = d;
    c->Node = p->NodeOrdinal;
    c->hRtContext = p->hContext;
    c->Flags = p->Flags;
    c->ContextId = static_cast<ULONG>(InterlockedIncrement(&W->NextContextId));
    c->RootSeg = 0;
    c->RootOffset = 0;
    c->RootEntries = 0;

    DXGK_CONTEXTINFO* ci = &p->ContextInfo;
    ci->DmaBufferSegmentSet = 1 << (EPI_WDDM_SEG_APERTURE - 1);
    ci->DmaBufferSize = EPI_WDDM_DMA_BUFFER_SIZE;
    ci->DmaBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);
    if (p->Flags.GdiContext)
    {
        ci->AllocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
        ci->PatchLocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    }
    else
    {
        ci->AllocationListSize = EPI_WDDM_ALLOCATION_LIST;
        ci->PatchLocationListSize = EPI_WDDM_PATCH_LIST;
    }
    p->hContext = c;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyContext(IN_CONST_HANDLE hContext)
{
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(c->Dev->W, EpiDdiDestroyContext);
    c->Magic = 0;
    ExFreePoolWithTag(c, EPI_WDDM_TAG);
    return STATUS_SUCCESS;
}

// ---- allocations (RosKmdAdapter.cpp) ----

NTSTATUS APIENTRY EpiWddmCreateAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiCreateAllocation);

    EPI_RESOURCE* newRes = NULL;
    if (p->Flags.Resource && p->hResource == NULL)
    {
        newRes = static_cast<EPI_RESOURCE*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*newRes), EPI_WDDM_TAG));
        if (newRes == NULL) { EpiFail(W, EpiDdiCreateAllocation, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
        newRes->Magic = EPI_RES_MAGIC;
    }

    NTSTATUS st = STATUS_SUCCESS;
    UINT done = 0;
    for (; done < p->NumAllocations; ++done)
    {
        DXGK_ALLOCATIONINFO* info = &p->pAllocationInfo[done];
        info->hAllocation = NULL;
        if (info->pPrivateDriverData == NULL || info->PrivateDriverDataSize != sizeof(EPI_ALLOC_DESC))
        {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        const EPI_ALLOC_DESC desc = *static_cast<const EPI_ALLOC_DESC*>(info->pPrivateDriverData);
        if (desc.Magic != EPI_ALLOC_MAGIC || desc.SizeBytes == 0)
        {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        // ROS: shared allocations (including the primary) are not CPU visible unless they live only in an
        // aperture segment; allocations that are flipped are not cached.
        // Section 9.21.91: the CPU-emulated UMD writes its presented surfaces with Lock2 and asks for EPI_ALLOC_CPUVIS;
        // those stay uncached. EPI_ALLOC_CACHED surfaces are only ever used by the CPU (WARP, GDI, the present blt), so
        // nothing reads past the cache. Not for primaries: dxgkrnl refuses them (v155 ETW "Cached ... and Primary flags
        // can't be specified", 0xC000000D) and DWM ends with 0xC00001AD.
        const BOOLEAN sharedOrPrimary = (desc.Flags & (EPI_ALLOC_SHARED | EPI_ALLOC_PRIMARY)) ? TRUE : FALSE;
        const BOOLEAN cpuVisible = (!sharedOrPrimary || (desc.Flags & EPI_ALLOC_CPUVIS)) ? TRUE : FALSE;
        // Section 9.21.93 (v112 ETW): "Cached CPUVisible allocations must have an aperture segment in their supported
        // segment set to be locked" -> uncached; "Shareable can only be used in combination with CpuVisible if the
        // supported segment set contains exclusively aperture segment" -> shared CPU-visible allocations live only in
        // the aperture. That includes the shadow surface: v113 ETW shows CDD's CreateDeviceBitmap failing the same
        // check for it, then DWM's flip is denied (0xC01E0005) and the device is removed.
        const BOOLEAN cached = (cpuVisible && (desc.Flags & (EPI_ALLOC_CACHED | EPI_ALLOC_PRIMARY)) == EPI_ALLOC_CACHED)
                                   ? TRUE : FALSE;
        const BOOLEAN inAperture = (cached ||
            (cpuVisible && (desc.Flags & (EPI_ALLOC_SHARED | EPI_ALLOC_APERTURE)) && !(desc.Flags & EPI_ALLOC_PRIMARY)))
            ? TRUE : FALSE;
        const ULONGLONG maxBytes = inAperture ? W->ApertureSize : W->VidMemSize;
        if ((ULONGLONG)desc.SizeBytes > maxBytes)
        {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        EPI_ALLOCATION* a = static_cast<EPI_ALLOCATION*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), EPI_WDDM_TAG));
        if (a == NULL) { st = STATUS_NO_MEMORY; break; }
        a->Magic = EPI_ALLOC_OBJ;
        a->Desc = desc;

        info->hAllocation = a;
        info->Alignment = PAGE_SIZE;
        info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        info->EvictionSegmentSet = 0;                       // do not evict into the aperture
        info->Flags.Value = 0;
        info->Flags.CpuVisible = cpuVisible ? 1 : 0;
        info->Flags.Cached = cached ? 1 : 0;
        const UINT segment = inAperture ? EPI_WDDM_SEG_APERTURE : EPI_WDDM_SEG_VIDMEM;
        info->HintedBank.Value = 0;
        info->MaximumRenamingListLength = 0;
        info->pAllocationUsageHint = NULL;
        info->PhysicalAdapterIndex = 0;
        info->PitchAlignedSize = 0;
        info->PreferredSegment.Value = 0;
        info->PreferredSegment.SegmentId0 = segment;
        info->Size = desc.SizeBytes;
        info->SupportedReadSegmentSet = 1 << (segment - 1);
        info->SupportedWriteSegmentSet = 1 << (segment - 1);

        const LONG live = InterlockedIncrement(&EPI_T(W, AllocLive));
        if (live > (LONG)W->T.AllocMax) { InterlockedExchange(&EPI_T(W, AllocMax), live); }
        InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), (LONG)desc.SizeBytes);
        if (desc.Flags & EPI_ALLOC_PRIMARY) { EPI_COUNT(W, AllocPrimary); }
        if (desc.Flags & EPI_ALLOC_SHADOW) { EPI_COUNT(W, AllocShadow); }
        if (desc.Flags & EPI_ALLOC_STAGING) { EPI_COUNT(W, AllocStaging); }
    }
    if (!NT_SUCCESS(st))
    {
        if (st == STATUS_INVALID_PARAMETER) { EPI_COUNT(W, AllocBadData); }
        for (UINT i = 0; i < done; ++i)
        {
            EPI_ALLOCATION* a = EpiAlloc(p->pAllocationInfo[i].hAllocation);
            if (a == NULL) { continue; }
            InterlockedDecrement(&EPI_T(W, AllocLive));
            InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), -(LONG)a->Desc.SizeBytes);
            a->Magic = 0;
            ExFreePoolWithTag(a, EPI_WDDM_TAG);
            p->pAllocationInfo[i].hAllocation = NULL;
        }
        if (newRes != NULL) { ExFreePoolWithTag(newRes, EPI_WDDM_TAG); }
        EpiFail(W, EpiDdiCreateAllocation, st);
        return st;
    }
    if (newRes != NULL) { p->hResource = newRes; }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyAllocation(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_DESTROYALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiDestroyAllocation);
    for (UINT i = 0; i < p->NumAllocations; ++i)
    {
        EPI_ALLOCATION* a = EpiAlloc(p->pAllocationList[i]);
        if (a == NULL) { continue; }
        InterlockedDecrement(&EPI_T(W, AllocLive));
        InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), -(LONG)a->Desc.SizeBytes);
        a->Magic = 0;
        ExFreePoolWithTag(a, EPI_WDDM_TAG);
    }
    if (p->Flags.DestroyResource && p->hResource != NULL)
    {
        EPI_RESOURCE* r = static_cast<EPI_RESOURCE*>(p->hResource);
        if (r->Magic == EPI_RES_MAGIC)
        {
            r->Magic = 0;
            ExFreePoolWithTag(r, EPI_WDDM_TAG);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDescribeAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_DESCRIBEALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiDescribeAllocation);
    EPI_ALLOCATION* a = EpiAlloc(p->hAllocation);
    if (a == NULL) { EpiFail(W, EpiDdiDescribeAllocation, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
    p->Width = a->Desc.Width;
    p->Height = a->Desc.Height;
    p->Format = a->Desc.Format;
    p->MultisampleMethod.NumSamples = 1;
    p->MultisampleMethod.NumQualityLevels = 0;
    p->RefreshRate = a->Desc.RefreshRate;
    return STATUS_SUCCESS;
}

static NTSTATUS EpiStdSurface(_Out_ EPI_ALLOC_DESC* d, ULONG Flags, UINT Width, UINT Height, D3DDDIFORMAT Format)
{
    if (Width == 0 || Height == 0 || Width > 16384 || Height > 16384 || !EpiIs32bpp(Format))
    {
        return STATUS_INVALID_PARAMETER;
    }
    d->Magic = EPI_ALLOC_MAGIC;
    d->Flags = Flags;
    d->Width = Width;
    d->Height = Height;
    d->Pitch = EpiSurfacePitch32(Width);   // must be WARP's own stride, see epi_surface.hxx
    d->Format = Format;
    d->SizeBytes = EpiSurfaceBytes32(Width, Height, (Flags & EPI_ALLOC_TRAILER) != 0);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmGetStandardAllocationDriverData(IN_CONST_HANDLE hAdapter,
                                                         INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiGetStandardAllocationDriverData);
    if (p->pAllocationPrivateDriverData == NULL || p->pResourcePrivateDriverData == NULL)
    {
        // First call: sizes only. ResourcePrivateDriverDataSize goes to CreateAllocation as PrivateDriverDataSize,
        // AllocationPrivateDriverDataSize as pAllocationInfo->PrivateDriverDataSize.
        p->ResourcePrivateDriverDataSize = sizeof(EPI_RES_DESC);
        p->AllocationPrivateDriverDataSize = sizeof(EPI_ALLOC_DESC);
        return STATUS_SUCCESS;
    }
    if (p->AllocationPrivateDriverDataSize < sizeof(EPI_ALLOC_DESC) || p->ResourcePrivateDriverDataSize < sizeof(EPI_RES_DESC))
    {
        EpiFail(W, EpiDdiGetStandardAllocationDriverData, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    EPI_ALLOC_DESC* d = static_cast<EPI_ALLOC_DESC*>(p->pAllocationPrivateDriverData);
    RtlZeroMemory(d, sizeof(*d));
    static_cast<EPI_RES_DESC*>(p->pResourcePrivateDriverData)->Magic = EPI_RES_MAGIC;

    NTSTATUS st;
    switch (p->StandardAllocationType)
    {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
    {
        const D3DKMDT_SHAREDPRIMARYSURFACEDATA* s = p->pCreateSharedPrimarySurfaceData;
        st = EpiStdSurface(d, EPI_ALLOC_PRIMARY | EPI_ALLOC_SHARED, s->Width, s->Height, s->Format);
        if (NT_SUCCESS(st))
        {
            d->SourceId = s->VidPnSourceId;
            d->RefreshRate = s->RefreshRate;
        }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
    {
        D3DKMDT_SHADOWSURFACEDATA* s = p->pCreateShadowSurfaceData;
        // Section 9.21.92: dxgkrnl requires the shadow surface to be CPU visible (v109 ETW AzureTriage "Driver did
        // not create CPUVisible allocation for standard allocation type 2", 0xC000000D) and stops the mode set.
        st = EpiStdSurface(d, EPI_ALLOC_SHADOW | EPI_ALLOC_SHARED | EPI_ALLOC_CPUVIS | EPI_ALLOC_CACHED,
                           s->Width, s->Height, s->Format);
        if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
    {
        D3DKMDT_STAGINGSURFACEDATA* s = p->pCreateStagingSurfaceData;
        st = EpiStdSurface(d, EPI_ALLOC_STAGING, s->Width, s->Height, D3DDDIFMT_A8R8G8B8);
        if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
    {
        // Section 9.21.92: dxgkrnl asks for GDI surfaces in WDDM 2.x even without GDI hardware acceleration, and
        // takes STATUS_NOT_SUPPORTED as an invalid NTSTATUS (v110 ETW AzureTriage "Driver failed to generate
        // pPrivateDriverData buffer"). Textures and staging surfaces become cached CPU-visible allocations (GDI and
        // WARP both use them with the CPU); an existing system-memory surface and lookup tables are refused.
        // Windows without flip model present into such a surface while DWM reads it: the trailer keeps them apart.
        D3DKMDT_GDISURFACEDATA* s = p->pCreateGdiSurfaceData;
        switch (s->Type)
        {
        case D3DKMDT_GDISURFACE_TEXTURE:
        case D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE:
        case D3DKMDT_GDISURFACE_STAGING:
        case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
            st = EpiStdSurface(d, EPI_ALLOC_CPUVIS | EPI_ALLOC_CACHED | EPI_ALLOC_TRAILER, s->Width, s->Height, s->Format);
            if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
            break;
        default:
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        break;
    }
    default:
        st = STATUS_INVALID_PARAMETER;   // not STATUS_NOT_SUPPORTED: dxgkrnl reports that as an invalid NTSTATUS
        break;
    }
    if (!NT_SUCCESS(st)) { EpiFail(W, EpiDdiGetStandardAllocationDriverData, st); }
    return st;
}

NTSTATUS APIENTRY EpiWddmOpenAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_OPENALLOCATION p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = d->W;
    EpiDdi(W, EpiDdiOpenAllocation);
    const DXGKRNL_INTERFACE* dx = W->Dxgk;
    UINT i = 0;
    for (; i < p->NumAllocations; ++i)
    {
        DXGK_OPENALLOCATIONINFO* oi = p->pOpenAllocation + i;
        DXGKARGCB_GETHANDLEDATA hd = {};
        hd.hObject = oi->hAllocation;
        hd.Type = DXGK_HANDLE_ALLOCATION;
        hd.Flags.DeviceSpecific = 0;
        void* hdata = dx->DxgkCbGetHandleData(&hd);
        EPI_ALLOCATION* a = EpiAlloc(hdata);
        if (a == NULL)
        {
            // Section 9.21.90: record what dxgkrnl handed back.
            if (hdata == NULL) { EPI_COUNT(W, OpenAllocNull); }
            else
            {
                EPI_COUNT(W, OpenAllocBadMagic);
                W->T.OpenAllocLastMagic = *static_cast<const ULONG*>(hdata);
            }
            W->T.OpenAllocLastPtrLow = (ULONG)(ULONG_PTR)hdata;
            W->T.OpenAllocLastNum = p->NumAllocations;
            W->T.OpenAllocLastFlags = *reinterpret_cast<const UINT*>(&p->Flags);
            W->T.OpenAllocLastPrivSize = p->PrivateDriverSize;
            W->T.OpenAllocLastAllocPrivSize = oi->PrivateDriverDataSize;
        }
        // v107 (section 9.21.90): in profile 2 every OpenAllocation comes with Flags.Create and DxgkCbGetHandleData
        // returns NULL for it; the allocation private data is passed here as well, so the device allocation is built
        // from that copy.
        const EPI_ALLOC_DESC* desc = (a != NULL) ? &a->Desc
            : (oi->pPrivateDriverData != NULL && oi->PrivateDriverDataSize == sizeof(EPI_ALLOC_DESC) &&
               static_cast<const EPI_ALLOC_DESC*>(oi->pPrivateDriverData)->Magic == EPI_ALLOC_MAGIC)
                ? static_cast<const EPI_ALLOC_DESC*>(oi->pPrivateDriverData) : NULL;
        EPI_DEVICE_ALLOCATION* da = (desc != NULL)
            ? static_cast<EPI_DEVICE_ALLOCATION*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*da), EPI_WDDM_TAG)) : NULL;
        if (da == NULL) { break; }
        da->Magic = EPI_DALLOC_OBJ;
        da->hKm = oi->hAllocation;
        da->Alloc = a;
        da->Desc = *desc;
        oi->hDeviceSpecificAllocation = da;
    }
    if (i == p->NumAllocations) { return STATUS_SUCCESS; }
    const NTSTATUS fail = (i < p->NumAllocations && p->pOpenAllocation[i].pPrivateDriverData != NULL)
        ? STATUS_INVALID_PARAMETER : STATUS_NO_MEMORY;
    for (UINT j = 0; j < i; ++j)
    {
        EPI_DEVICE_ALLOCATION* da = static_cast<EPI_DEVICE_ALLOCATION*>(p->pOpenAllocation[j].hDeviceSpecificAllocation);
        da->Magic = 0;
        ExFreePoolWithTag(da, EPI_WDDM_TAG);
        p->pOpenAllocation[j].hDeviceSpecificAllocation = NULL;
    }
    EpiFail(W, EpiDdiOpenAllocation, fail);
    return fail;
}

NTSTATUS APIENTRY EpiWddmCloseAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_CLOSEALLOCATION p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(d->W, EpiDdiCloseAllocation);
    for (UINT i = 0; i < p->NumAllocations; ++i)
    {
        EPI_DEVICE_ALLOCATION* da = static_cast<EPI_DEVICE_ALLOCATION*>(p->pOpenHandleList[i]);
        if (da == NULL || da->Magic != EPI_DALLOC_OBJ) { continue; }
        da->Magic = 0;
        ExFreePoolWithTag(da, EPI_WDDM_TAG);
    }
    return STATUS_SUCCESS;
}
