// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// ---- adapter DDIs ----

#define EPI_QAI_SMALL(W) do { EpiFail((W), EpiDdiQueryAdapterInfo, STATUS_BUFFER_TOO_SMALL); return STATUS_BUFFER_TOO_SMALL; } while (0)

struct EPI_TSENS_MMIO_IO
{
    PUCHAR Srot;
    PUCHAR Tm;
    unsigned int ReadSrot(unsigned int offset) const
    {
        return static_cast<unsigned int>(READ_REGISTER_ULONG(reinterpret_cast<volatile ULONG*>(Srot + offset)));
    }
    unsigned int ReadTm(unsigned int offset) const
    {
        return static_cast<unsigned int>(READ_REGISTER_ULONG(reinterpret_cast<volatile ULONG*>(Tm + offset)));
    }
};

static ULONG EpiWddmReadGpuTempDeciC(_In_ const EPI_WDDM* W)
{
    if (W == NULL || W->TsensSrot == NULL || W->TsensTm == NULL)
    {
        return 0u;
    }
    const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
    if (soc->TsensSrotBase == 0ULL || soc->TsensTmBase == 0ULL ||
        soc->TsensSensorCount == 0u || soc->TsensSensorMask == 0u)
    {
        return 0u;
    }
    EPI_TSENS_MMIO_IO io = { W->TsensSrot, W->TsensTm };
    return static_cast<ULONG>(EpiTsensReadMaxDeciC(io, soc->TsensSensorCount, soc->TsensSensorMask,
                                                   soc->TsensMinDeciC, soc->TsensMaxDeciC));
}

static VOID EpiSegmentVidMem4(_In_ const EPI_WDDM* W, _Out_ DXGK_SEGMENTDESCRIPTOR4* d)
{
    RtlZeroMemory(d, sizeof(*d));
    d->BaseAddress.QuadPart = 0;
    d->Flags.CpuVisible = TRUE;
    d->Flags.CacheCoherent = FALSE;
    d->Flags.DirectFlip = TRUE;
    d->Flags.PreservedDuringStandby = TRUE;
    d->Flags.PreservedDuringHibernate = TRUE;
    d->CpuTranslatedAddress = W->VidMemPa;
    d->Size = W->VidMemSize;
}

static VOID EpiSegmentAperture4(_In_ const EPI_WDDM* W, _Out_ DXGK_SEGMENTDESCRIPTOR4* d)
{
    RtlZeroMemory(d, sizeof(*d));
    d->Flags.Aperture = TRUE;
    d->Flags.CacheCoherent = TRUE;
    d->Flags.CpuVisible = TRUE;                      // legacy requirement (ROS); never mapped
    d->BaseAddress.QuadPart = EPI_WDDM_APERTURE_BASE;
    d->CpuTranslatedAddress.QuadPart = (LONGLONG)0xFFFFFFFE00000000ULL;
    d->Size = (SIZE_T)W->ApertureSize;
    d->CommitLimit = d->Size;
}

NTSTATUS APIENTRY EpiWddmQueryAdapterInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_QUERYADAPTERINFO p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL)
    {
        // Before StartDevice (DXGKQAITYPE_WDDMDEVICECAPS is asked after AddDevice): never the display-only caps.
        if ((ULONG)p->Type < 32) { InterlockedOr(&g_EpiPreQaiMask, (LONG)(1u << (ULONG)p->Type)); }
        InterlockedExchange(&g_EpiPreQaiLast, (LONG)p->Type);
        if (p->Type == DXGKQAITYPE_WDDMDEVICECAPS && p->OutputDataSize >= sizeof(DXGK_WDDMDEVICECAPS))
        {
            static_cast<DXGK_WDDMDEVICECAPS*>(p->pOutputData)->WDDMVersion = EpiWddmVersionFor(g_EpiWddmProfile);
            return STATUS_SUCCESS;
        }
        return STATUS_NOT_SUPPORTED;
    }
    EpiDdi(W, EpiDdiQueryAdapterInfo);
    if ((ULONG)p->Type < 32) { InterlockedOr(&EPI_T(W, QaiMask), (LONG)(1u << (ULONG)p->Type)); }
    else if ((ULONG)p->Type < 64) { InterlockedOr(&EPI_T(W, QaiMaskHi), (LONG)(1u << ((ULONG)p->Type - 32))); }
    const BOOLEAN v2 = (W->Profile != EPI_WDDM_PROFILE_V13) ? TRUE : FALSE;
    const BOOLEAN gpuMmu = (W->Profile == EPI_WDDM_PROFILE_GPUMMU) ? TRUE : FALSE;

    switch (p->Type)
    {
    case DXGKQAITYPE_DRIVERCAPS:
    {
        // dxgkrnl passes the DXGK_DRIVERCAPS size of the DDI version given to DxgkInitialize (section 9.21.75),
        // which is smaller than this build's: fill a full copy and return the part that was asked for.
        InterlockedExchange(&EPI_T(W, DriverCapsSize), (LONG)p->OutputDataSize);
        if (p->OutputDataSize < FIELD_OFFSET(DXGK_DRIVERCAPS, WDDMVersion) + sizeof(DXGK_WDDMVERSION)) { EPI_QAI_SMALL(W); }
        DXGK_DRIVERCAPS caps;
        DXGK_DRIVERCAPS* c = &caps;
        RtlZeroMemory(c, sizeof(*c));
        c->HighestAcceptableAddress.QuadPart = -1;
        c->PresentationCaps.SupportSoftwareDeviceBitmaps = TRUE;
        c->PresentationCaps.NoScreenToScreenBlt = TRUE;      // ROS: screen to screen blt is slow
        c->PresentationCaps.NoOverlapScreenBlt = TRUE;
        c->PresentationCaps.MaxTextureWidthShift = 3;        // 16K x 16K redirection bitmaps
        c->PresentationCaps.MaxTextureHeightShift = 3;
        // Flip by MMIO at VSync, at most one pending (ROS). Here the "MMIO" is the CPU scanout copy, and the flip
        // completes when the VSync after the copy reports the new address.
        c->FlipCaps.FlipOnVSyncMmIo = TRUE;
        c->MaxQueuedFlipOnVSync = 1;
        c->FlipCaps.FlipOnVSyncWithNoWait = TRUE;
        c->FlipCaps.FlipIndependent = TRUE;                  // required for WDDM 1.3
        c->SchedulingCaps.MultiEngineAware = 1;
        c->SchedulingCaps.PreemptionAware = 1;
        if (gpuMmu)
        {
            c->MemoryManagementCaps.VirtualAddressingSupported = 1;   // COS with COS_GPUVA_SUPPORT
            c->MemoryManagementCaps.GpuMmuSupported = 1;
        }
        c->GpuEngineTopology.NbAsymetricProcessingNodes = EPI_WDDM_NODES;
        c->WDDMVersion = W->WddmVersion;
        c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
        c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
        c->SupportNonVGA = TRUE;                             // DxgkDdiStopDeviceAndReleasePostDisplayOwnership
        c->SupportSmoothRotation = TRUE;
        c->SupportPerEngineTDR = TRUE;                       // ROS and COS (QueryEngineStatus, ResetEngine)
        c->SupportDirectFlip = 1;
        // Milestone C (W-7b-2): opt into WDDM runtime PoFx only when EpiDeepStandby >= 1 (Mode 0 stays untouched).
        if (W->Bdd != NULL && EpiPofxGetNumComponents(&W->Bdd->EpiDsiMut()->Pofx) > 0u)
        {
            c->SupportRuntimePowerManagement = TRUE;
        }
        // EpiCapsX (section 9.21.85)
        if (g_EpiCapsX & 0x01) { c->MemoryManagementCaps.CrossAdapterResource = 1; }
        // W-3d: retired the 0x02 capability experiment. A CP job can only
        // drain at a DMA buffer boundary, never between primitives/dispatches.
        if (g_EpiCapsX & 0x04) { c->SupportDirectFlip = 0; }
        if (g_EpiCapsX & 0x08) { c->MiscCaps.SupportContextlessPresent = 1; }
        if (g_EpiCapsX & 0x10) { c->SchedulingCaps.MultiEngineAware = 0; c->SchedulingCaps.PreemptionAware = 0; }
        if (g_EpiCapsX & 0x20) { c->SupportSmoothRotation = FALSE; }
        RtlCopyMemory(p->pOutputData, c, min((SIZE_T)p->OutputDataSize, sizeof(*c)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_WDDMDEVICECAPS:
    {
        if (p->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS)) { EPI_QAI_SMALL(W); }
        static_cast<DXGK_WDDMDEVICECAPS*>(p->pOutputData)->WDDMVersion = W->WddmVersion;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT3:
    {
        if (v2) { break; }   // profiles 1 and 2 report QUERYSEGMENT4
        if (p->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT3)) { EPI_QAI_SMALL(W); }
        DXGK_QUERYSEGMENTOUT3* q = static_cast<DXGK_QUERYSEGMENTOUT3*>(p->pOutputData);
        if (q->pSegmentDescriptor == NULL)
        {
            q->NbSegment = 2;
            return STATUS_SUCCESS;
        }
        q->PagingBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);   // same as DmaBufferPrivateDataSize
        q->PagingBufferSegmentId = EPI_WDDM_SEG_APERTURE;
        q->PagingBufferSize = EPI_WDDM_PAGING_BUFFER_SIZE;
        DXGK_SEGMENTDESCRIPTOR3* d = q->pSegmentDescriptor;
        RtlZeroMemory(&d[0], sizeof(d[0]));
        d[0].Flags.Aperture = TRUE;
        d[0].Flags.CacheCoherent = TRUE;
        d[0].Flags.CpuVisible = TRUE;                      // legacy requirement (ROS); never mapped
        d[0].BaseAddress.QuadPart = EPI_WDDM_APERTURE_BASE;
        d[0].CpuTranslatedAddress.QuadPart = (LONGLONG)0xFFFFFFFE00000000ULL;
        d[0].Size = (SIZE_T)W->ApertureSize;
        d[0].CommitLimit = d[0].Size;
        RtlZeroMemory(&d[1], sizeof(d[1]));
        d[1].BaseAddress.QuadPart = 0;
        d[1].Flags.CpuVisible = TRUE;
        d[1].Flags.CacheCoherent = FALSE;
        d[1].Flags.DirectFlip = TRUE;
        d[1].Flags.PreservedDuringStandby = TRUE;
        d[1].Flags.PreservedDuringHibernate = TRUE;
        d[1].CpuTranslatedAddress = W->VidMemPa;
        d[1].Size = W->VidMemSize;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT4:
    {
        if (!v2) { break; }
        if (p->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4)) { EPI_QAI_SMALL(W); }
        DXGK_QUERYSEGMENTOUT4* q = static_cast<DXGK_QUERYSEGMENTOUT4*>(p->pOutputData);
        if (q->pSegmentDescriptor == NULL)
        {
            q->NbSegment = 2;
            return STATUS_SUCCESS;
        }
        const SIZE_T stride = q->SegmentDescriptorStride ? q->SegmentDescriptorStride : sizeof(DXGK_SEGMENTDESCRIPTOR4);
        if (stride < sizeof(DXGK_SEGMENTDESCRIPTOR4) || q->NbSegment < 2) { EPI_QAI_SMALL(W); }
        q->PagingBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);
        q->PagingBufferSegmentId = 0;                      // physically contiguous system memory (COS)
        q->PagingBufferSize = EPI_WDDM_PAGING_BUFFER_SIZE;
        EpiSegmentAperture4(W, reinterpret_cast<DXGK_SEGMENTDESCRIPTOR4*>(q->pSegmentDescriptor));
        EpiSegmentVidMem4(W, reinterpret_cast<DXGK_SEGMENTDESCRIPTOR4*>(q->pSegmentDescriptor + stride));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
    {
        if (p->OutputDataSize < sizeof(UINT)) { EPI_QAI_SMALL(W); }
        *static_cast<UINT*>(p->pOutputData) = (W->Bdd != NULL) ? EpiPofxGetNumComponents(&W->Bdd->EpiDsiMut()->Pofx) : 0u;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_POWERCOMPONENTINFO:
    {
        if (p->InputDataSize < sizeof(UINT) || p->pInputData == NULL) { return STATUS_INVALID_PARAMETER; }
        if (p->OutputDataSize < sizeof(DXGK_POWER_RUNTIME_COMPONENT)) { EPI_QAI_SMALL(W); }
        if (W->Bdd == NULL) { return STATUS_DEVICE_NOT_READY; }
        const UINT idx = *static_cast<const UINT*>(p->pInputData);
        EPI_POFX_STATE* pofx = &W->Bdd->EpiDsiMut()->Pofx;
        const NTSTATUS st = EpiPofxFillComponentInfo(pofx, idx,
                                static_cast<DXGK_POWER_RUNTIME_COMPONENT*>(p->pOutputData));
        if (NT_SUCCESS(st)) { EpiPofxMarkRegistered(pofx); }
        return st;
    }
    case DXGKQAITYPE_GPUMMUCAPS:
    {
        if (!gpuMmu) { break; }
        InterlockedExchange(&EPI_T(W, GpuMmuCapsSize), (LONG)p->OutputDataSize);
        if (p->OutputDataSize < FIELD_OFFSET(DXGK_GPUMMUCAPS, PageTableLevelCount) + sizeof(UINT)) { EPI_QAI_SMALL(W); }
        DXGK_GPUMMUCAPS mmu;
        DXGK_GPUMMUCAPS* m = &mmu;
        RtlZeroMemory(m, sizeof(*m));
        const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
        m->ReadOnlyMemorySupported = 1;
        m->ZeroInPteSupported = 1;
        m->CacheCoherentMemorySupported = 1;
        m->DualPteSupported = 0;                           // single 4 KB leaf granule (64 KB tile = 16 x 4 KB)
        m->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
        m->VirtualAddressBitCount = (soc->VaBits <= EPI_GPUVA_BITS) ? soc->VaBits : EPI_GPUVA_BITS;
        m->LeafPageTableSizeFor64KPagesInBytes = 0;        // no 64 KB pages
        m->PageTableLevelCount = EPI_PT_LEVELS;
        RtlCopyMemory(p->pOutputData, m, min((SIZE_T)p->OutputDataSize, sizeof(*m)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_PAGETABLELEVELDESC:
    {
        if (!gpuMmu) { break; }
        if (p->InputDataSize < sizeof(DXGK_QUERYPAGETABLELEVELDESCIN) || p->pInputData == NULL)
        {
            EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        const UINT level = static_cast<const DXGK_QUERYPAGETABLELEVELDESCIN*>(p->pInputData)->LevelIndex;
        if (level >= EPI_PT_LEVELS) { EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
        if (p->OutputDataSize < sizeof(DXGK_PAGE_TABLE_LEVEL_DESC)) { EPI_QAI_SMALL(W); }
        DXGK_PAGE_TABLE_LEVEL_DESC* l = static_cast<DXGK_PAGE_TABLE_LEVEL_DESC*>(p->pOutputData);
        l->PageTableIndexBitCount = EPI_PT_INDEX_BITS_AT(level);
        l->PageTableSegmentId = 0;                         // system memory (CPU_VIRTUAL: not a local segment)
        l->PagingProcessPageTableSegmentId = 0;
        l->PageTableSizeInBytes = EPI_PT_BYTES_AT(level);
        l->PageTableAlignmentInBytes = EPI_PT_BYTES_AT(level);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_UMDRIVERPRIVATE:
    {
        if (p->OutputDataSize < sizeof(EPI_UMD_ADAPTER_INFO)) { EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_BUFFER_TOO_SMALL); return STATUS_BUFFER_TOO_SMALL; }
        EPI_UMD_ADAPTER_INFO* u = static_cast<EPI_UMD_ADAPTER_INFO*>(p->pOutputData);
        u->Magic = 0x4D555045u;   // 'EPUM'
        u->Version = 1;
        u->WddmVersion = (ULONG)W->WddmVersion;
        u->VidMemBytes = (ULONG)W->VidMemSize;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_HISTORYBUFFERPRECISION:
    {
        const UINT n = p->OutputDataSize / sizeof(DXGKARG_HISTORYBUFFERPRECISION);
        for (UINT i = 0; i < n; ++i)
        {
            static_cast<DXGKARG_HISTORYBUFFERPRECISION*>(p->pOutputData)[i].PrecisionBits = 64;
        }
        return STATUS_SUCCESS;
    }
    // v95 (section 9.21.80): dxgkrnl treats STATUS_NOT_SUPPORTED from these WDDM 2.x types as an invalid
    // status and ends StartDevice with it (ETW AzureTriage "Adapter StartDevice has completed with status
    // 0xC00000BB"), so the adapter is never published to user mode. Each now answers with neutral data.
    case DXGKQAITYPE_PHYSICALADAPTERCAPS:
    {
        if (!v2 || p->OutputDataSize < FIELD_OFFSET(DXGK_PHYSICALADAPTERCAPS, Flags) + sizeof(UINT)) { break; }
        DXGK_PHYSICALADAPTERCAPS c = {};
        c.NumExecutionNodes = EPI_WDDM_NODES; // 0=3D+Paging, 1=Copy (avoids dxgmms2 1-node VidSchiSelectContext livelock)
        c.PagingNodeIndex = 0;
        c.DxgkPhysicalAdapterHandle = W->Dxgk->DeviceHandle;
        c.Flags.GpuMmuSupported = gpuMmu ? 1 : 0;
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        RtlCopyMemory(p->pOutputData, &c, min((SIZE_T)p->OutputDataSize, sizeof(c)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES:
        // No overrides: all zero (the panel's EDID stays the source).
        if (p->OutputDataSize < sizeof(DXGK_COLORIMETRY)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        return STATUS_SUCCESS;
    case DXGKQAITYPE_DISPLAYID_DESCRIPTOR:
        // No DisplayID block (the panel is described by the EDID of QueryDeviceDescriptor).
        if (p->OutputDataSize < sizeof(DXGK_QUERYDISPLAYIDOUT)) { break; }
        static_cast<DXGK_QUERYDISPLAYIDOUT*>(p->pOutputData)->Length = 0;
        return STATUS_SUCCESS;
    case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
    {
        // EpiQai24 bits 0-3 (section 9.21.82):
        //   0 (default): advertise thermal/bandwidth caps when active SoC exposes TSENS
        //   1: force caps; 2: STATUS_NOT_SUPPORTED; 3: all-zero caps.
        const ULONG mode = g_EpiQai24 & 0xF;
        if (mode == 2 || p->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATACAPS)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
        if (mode == 1 || (mode == 0 && soc->TsensTmBase != 0ULL))
        {
            DXGK_ADAPTER_PERFDATACAPS* c = static_cast<DXGK_ADAPTER_PERFDATACAPS*>(p->pOutputData);
            c->MaxMemoryBandwidth = 51200000000ULL;   // LPDDR5, 4 x 16 bit at 3200 MHz
            c->TemperatureMax = 1050;                 // deci-Celsius, as DXGK_ADAPTER_PERFDATA.Temperature
            c->TemperatureWarning = 950;
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_ADAPTERPERFDATA:
    {
        if ((g_EpiQai24 & 0xF) == 2 || p->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATA)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        DXGK_ADAPTER_PERFDATA* d = static_cast<DXGK_ADAPTER_PERFDATA*>(p->pOutputData);
        d->MemoryFrequency = 3200000000ULL;
        d->MaxMemoryFrequency = 3200000000ULL;
        d->Temperature = EpiWddmReadGpuTempDeciC(W);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUVERSION:
    {
        // EpiQai24 bits 4-7 (section 9.21.82).
        const ULONG mode = (g_EpiQai24 >> 4) & 0xF;
        if (mode == 2 || p->OutputDataSize < sizeof(DXGK_GPUVERSION)) { break; }
        DXGK_GPUVERSION* g = static_cast<DXGK_GPUVERSION*>(p->pOutputData);
        RtlZeroMemory(g, sizeof(*g));
        if (mode != 3)
        {
            const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
            static const WCHAR none[] = L"none", one[] = L"1.0";
            static_assert(sizeof(none) <= sizeof(g->BiosVersion), "name");
            if (mode == 1) { RtlCopyMemory(g->BiosVersion, one, sizeof(one)); }
            else { RtlCopyMemory(g->BiosVersion, none, sizeof(none)); }
            RtlStringCbPrintfW(g->GpuArchitecture, sizeof(g->GpuArchitecture), L"Adreno %u", soc->GpuId);
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_64BITONLYCAPS:
        // v96 (section 9.21.80): asked for every DDI version; the UMD exists for ARM64 only.
        if (p->OutputDataSize < sizeof(DXGK_64_BIT_ONLY_CAPS)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        static_cast<DXGK_64_BIT_ONLY_CAPS*>(p->pOutputData)->SupportsOnly64Bit = 1;
        return STATUS_SUCCESS;
    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        return BddDdiQueryAdapterInfo(hAdapter, p);
    default:
        break;
    }
    InterlockedIncrement(&EPI_T(W, QaiUnknownCount));
    InterlockedExchange(&EPI_T(W, QaiUnknownLast), (LONG)p->Type);
    return STATUS_NOT_SUPPORTED;
}
