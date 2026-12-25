// Epinephrine UMD, W-1c-2 step B (G0_GPU_SURVEY section 9.21.91): the WDDM 2.0 device
// (D3DWDDM2_0DDI_DEVICEFUNCS + DXGI 1.4), used when the runtime picks D3DWDDM2_0 (umd.cfg Versions=3).
// SPDX-License-Identifier: MIT
// Included by epiumd.cpp after the stub tables and the shared device DDIs.
//
// The GPU is not used yet: every resource lives in CPU memory and Clear / Copy / UpdateSubresource / Map run on the
// CPU. Resources that can be presented or shared get a KMD allocation (EPI_ALLOC_DESC private data) that is made
// resident and stays mapped with Lock2 for its whole life, so the CPU writes land in video memory and a flip shows
// them (the KMD scans the flipped allocation out). Draws and shaders stay logging stubs (W-6).

#include "epi_umd_pm4.hxx"

#define EPI_UMD_ALLOC_MAGIC   0x43415045u   // 'EPAC', EPI_ALLOC_MAGIC
#define EPI_UMD_ALLOC_PRIMARY 0x1           // EPI_ALLOC_PRIMARY
#define EPI_UMD_ALLOC_SHARED  0x8           // EPI_ALLOC_SHARED
#define EPI_UMD_ALLOC_CPUVIS  0x10          // EPI_ALLOC_CPUVIS (KMD v109)
#define EPI_UMD_RES_MAGIC     0x53525045u   // 'EPRS'
#define EPI_UMD_RTV_MAGIC     0x56525045u   // 'EPRV'
#define EPI_UMD_SHARED_MAGIC  0x48535045u   // 'EPSH'

// Same layout as EPI_ALLOC_DESC in epi_wddm.hxx (allocation private data, checked by the KMD).
struct EPI_UMD_ALLOC_DESC
{
    ULONG Magic;
    ULONG Flags;
    ULONG Width, Height;
    ULONG Pitch;
    D3DDDIFORMAT Format;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_RATIONAL RefreshRate;
    ULONG SizeBytes;
};
static_assert(sizeof(EPI_UMD_ALLOC_DESC) == 40, "EPI_ALLOC_DESC is 40 bytes (section 9.21.90)");

// Resource private data of the KMD resource; OpenResource reads it back in the other process.
struct EPI_UMD_SHARED_DESC
{
    ULONG Magic;
    UINT Dim;
    DXGI_FORMAT Format;
    UINT Width, Height, Depth, MipLevels, ArraySize, BindFlags, MiscFlags;
};

// What RotateResourceIdentities moves between resources.
struct EPI_UMD_BODY
{
    BYTE* Data;                 // HeapAlloc memory, or the Lock2 mapping of hAlloc
    SIZE_T Bytes;
    D3DKMT_HANDLE hAlloc;       // 0: system memory only
    D3DKMT_HANDLE hKMResource;
    D3DGPU_VIRTUAL_ADDRESS GpuVa; // W-5b: mapped GPU VA in process GpuMmu address space
    BOOL Heap;
};

struct EPI_UMD_RESOURCE
{
    ULONG Magic;
    D3D10DDI_HRTRESOURCE hRt;
    UINT Dim;
    DXGI_FORMAT Format;
    UINT Width, Height, Depth, MipLevels, ArraySize;
    UINT BindFlags, MiscFlags, Usage, MapFlags;
    UINT BlockW, BlockBytes;    // texels per block side (1 or 4), bytes per block
    SIZE_T SliceBytes;          // one array slice, all mips
    BOOL Primary, Opened;
    LONG Id;                    // section 9.21.94: names the resource in the copy log (C = created, O = opened)
    EPI_UMD_BODY B;
};

// Section 9.21.94: the first copies of each kind, to see which operation puts what on the screen.
static volatile LONG g_EpiCopyLogs;
static volatile LONG g_EpiOpenIds;
static BOOL EpiCopyLogOn() { return InterlockedIncrement(&g_EpiCopyLogs) <= 160; }
static char EpiResKind(const EPI_UMD_RESOURCE* r) { return r->Opened ? 'O' : 'C'; }

struct EPI_UMD_RTV
{
    ULONG Magic;
    EPI_UMD_RESOURCE* Res;
    DXGI_FORMAT Format;
    UINT Mip, FirstSlice, Slices;
};

static EPI_UMD_DEVICE* EpiDev(D3D10DDI_HDEVICE h) { return static_cast<EPI_UMD_DEVICE*>(h.pDrvPrivate); }
static EPI_UMD_RESOURCE* EpiRes(D3D10DDI_HRESOURCE h)
{
    EPI_UMD_RESOURCE* r = static_cast<EPI_UMD_RESOURCE*>(h.pDrvPrivate);
    return (r != NULL && r->Magic == EPI_UMD_RES_MAGIC) ? r : NULL;
}
static EPI_UMD_RESOURCE* EpiResX(DXGI_DDI_HRESOURCE h)
{
    D3D10DDI_HRESOURCE r = { reinterpret_cast<void*>(h) };
    return EpiRes(r);
}

static void EpiFormatInfo(DXGI_FORMAT f, UINT* BlockW, UINT* Bytes)
{
    *BlockW = 1;
    if (f >= DXGI_FORMAT_R32G32B32A32_TYPELESS && f <= DXGI_FORMAT_R32G32B32A32_SINT) { *Bytes = 16; return; }
    if (f >= DXGI_FORMAT_R32G32B32_TYPELESS && f <= DXGI_FORMAT_R32G32B32_SINT) { *Bytes = 12; return; }
    if (f >= DXGI_FORMAT_R16G16B16A16_TYPELESS && f <= DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) { *Bytes = 8; return; }
    if (f >= DXGI_FORMAT_R10G10B10A2_TYPELESS && f <= DXGI_FORMAT_X24_TYPELESS_G8_UINT) { *Bytes = 4; return; }
    if (f >= DXGI_FORMAT_R8G8_TYPELESS && f <= DXGI_FORMAT_R16_SINT) { *Bytes = 2; return; }
    if (f >= DXGI_FORMAT_R8_TYPELESS && f <= DXGI_FORMAT_R1_UNORM) { *Bytes = 1; return; }
    if (f >= DXGI_FORMAT_R9G9B9E5_SHAREDEXP && f <= DXGI_FORMAT_G8R8_G8B8_UNORM) { *Bytes = 4; return; }
    if ((f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC1_UNORM_SRGB) ||
        (f >= DXGI_FORMAT_BC4_TYPELESS && f <= DXGI_FORMAT_BC4_SNORM)) { *BlockW = 4; *Bytes = 8; return; }
    if ((f >= DXGI_FORMAT_BC2_TYPELESS && f <= DXGI_FORMAT_BC3_UNORM_SRGB) ||
        (f >= DXGI_FORMAT_BC5_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) ||
        (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB)) { *BlockW = 4; *Bytes = 16; return; }
    if (f == DXGI_FORMAT_B5G6R5_UNORM || f == DXGI_FORMAT_B5G5R5A1_UNORM || f == DXGI_FORMAT_B4G4R4A4_UNORM) { *Bytes = 2; return; }
    *Bytes = 4;   // B8G8R8A8 / X8 family and anything not listed
}

// The D3DDDIFORMAT the KMD reports for the allocation (DescribeAllocation).
static D3DDDIFORMAT EpiDdiFormat(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return D3DDDIFMT_A8R8G8B8;
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return D3DDDIFMT_X8R8G8B8;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return D3DDDIFMT_A8B8G8R8;
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return D3DDDIFMT_A2B10G10R10;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return D3DDDIFMT_A16B16G16R16F;
    default:
        return D3DDDIFMT_UNKNOWN;
    }
}

static UINT EpiMipDim(UINT v, UINT m) { v >>= m; return v ? v : 1; }
static UINT EpiRowPitch(const EPI_UMD_RESOURCE* r, UINT mip)
{
    if (r->Dim == D3D10DDIRESOURCE_BUFFER) { return r->Width; }
    return ((EpiMipDim(r->Width, mip) + r->BlockW - 1) / r->BlockW) * r->BlockBytes;
}
static UINT EpiRows(const EPI_UMD_RESOURCE* r, UINT mip)
{
    if (r->Dim == D3D10DDIRESOURCE_BUFFER || r->Dim == D3D10DDIRESOURCE_TEXTURE1D) { return 1; }
    return (EpiMipDim(r->Height, mip) + r->BlockW - 1) / r->BlockW;
}
static UINT EpiDepth(const EPI_UMD_RESOURCE* r, UINT mip)
{
    return (r->Dim == D3D10DDIRESOURCE_TEXTURE3D) ? EpiMipDim(r->Depth, mip) : 1;
}
static SIZE_T EpiMipBytes(const EPI_UMD_RESOURCE* r, UINT mip)
{
    return (SIZE_T)EpiRowPitch(r, mip) * EpiRows(r, mip) * EpiDepth(r, mip);
}

// Subresource -> byte offset in the body and its mip level; FALSE if out of range or no memory.
static BOOL EpiSub(const EPI_UMD_RESOURCE* r, UINT Sub, SIZE_T* Offset, UINT* Mip)
{
    const UINT mip = Sub % r->MipLevels;
    const UINT slice = Sub / r->MipLevels;
    if (slice >= r->ArraySize || r->B.Data == NULL) { return FALSE; }
    SIZE_T off = slice * r->SliceBytes;
    for (UINT m = 0; m < mip; ++m) { off += EpiMipBytes(r, m); }
    *Offset = off;
    *Mip = mip;
    return TRUE;
}

static void EpiSetError(EPI_UMD_DEVICE* d, HRESULT hr)
{
    if (d->Um != NULL && d->Um->pfnSetErrorCb != NULL) { d->Um->pfnSetErrorCb(d->hRtCoreLayer, hr); }
}

// MakeResident and wait for the paging fence (section 9.21.90: a GPU access to a non-resident allocation removes
// the device; the CPU emulation never reads it from the GPU, but the flip does).
static HRESULT EpiMakeResident(EPI_UMD_DEVICE* d, D3DKMT_HANDLE h)
{
    if (d->hPagingQueue == 0 || d->Kt->pfnMakeResidentCb == NULL) { return S_FALSE; }
    D3DDDI_MAKERESIDENT mr = {};
    mr.hPagingQueue = d->hPagingQueue;
    mr.NumAllocations = 1;
    mr.AllocationList = &h;
    mr.Flags.MustSucceed = 1;
    HRESULT hr = d->Kt->pfnMakeResidentCb(d->hRtDevice.handle, &mr);
    if (hr == E_PENDING)
    {
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
        w.ObjectCount = 1;
        w.ObjectHandleArray = &d->hPagingFence;
        w.FenceValueArray = &mr.PagingFenceValue;
        hr = d->Kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
        if (SUCCEEDED(hr)) { hr = S_OK; }
    }
    return hr;
}

static HRESULT EpiMapGpuVa(EPI_UMD_DEVICE* d, D3DKMT_HANDLE hAlloc, ULONG SizeBytes, BOOL Writable,
                           D3DGPU_VIRTUAL_ADDRESS* pVa)
{
    *pVa = 0;
    if (d->hPagingQueue == 0 || d->Kt->pfnMapGpuVirtualAddressCb == NULL || hAlloc == 0 || SizeBytes == 0)
    {
        return S_FALSE;
    }
    D3DDDI_MAPGPUVIRTUALADDRESS m = {};
    m.hPagingQueue = d->hPagingQueue;
    m.hAllocation = hAlloc;
    m.SizeInPages = (SizeBytes + 0xFFFu) / 0x1000u;
    m.Protection.Write = Writable ? 1u : 0u;
    HRESULT hr = d->Kt->pfnMapGpuVirtualAddressCb(d->hRtDevice.handle, &m);
    if (hr == E_PENDING)
    {
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
        w.ObjectCount = 1;
        w.ObjectHandleArray = &d->hPagingFence;
        w.FenceValueArray = &m.PagingFenceValue;
        hr = d->Kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
        if (SUCCEEDED(hr)) { hr = S_OK; }
    }
    if (SUCCEEDED(hr)) { *pVa = m.VirtualAddress; }
    return hr;
}

static void EpiGpuWait(EPI_UMD_DEVICE* d)
{
    if (d == NULL || !d->PendingGpu || d->hRenderFence == 0) { return; }
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
    w.ObjectCount = 1;
    w.ObjectHandleArray = &d->hRenderFence;
    w.FenceValueArray = &d->RenderFenceVal;
    const HRESULT hr = d->Kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
    if (FAILED(hr)) { EpiLog("GpuWait fence=%llu -> 0x%08X", (unsigned long long)d->RenderFenceVal, (UINT)hr); }
    MemoryBarrier();
    d->PendingGpu = FALSE;
    d->Gpu3dVbDirty = FALSE;
}

static void EpiGpuFlush(EPI_UMD_DEVICE* d, BOOL WaitForCompletion)
{
    if (d == NULL || !d->GpuReady) { return; }
    if (d->CmdDw != 0)
    {
        MemoryBarrier();
        D3DDDICB_SUBMITCOMMAND sc = {};
        sc.Commands = d->CmdGpuVa;
        sc.CommandLength = d->CmdDw * 4u;
        sc.BroadcastContextCount = 1;
        sc.BroadcastContext[0] = d->hContext;
        const HRESULT hrSub = d->Kt->pfnSubmitCommandCb(d->hRtDevice.handle, &sc);
        d->CmdDw = 0;
        if (SUCCEEDED(hrSub))
        {
            ++d->RenderFenceVal;
            D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {};
            sig.ObjectCount = 1;
            sig.ObjectHandleArray = &d->hRenderFence;
            sig.BroadcastContextCount = 1;
            sig.BroadcastContextArray = &d->hContext;
            sig.MonitoredFenceValueArray = &d->RenderFenceVal;
            const HRESULT hrSig = d->Kt->pfnSignalSynchronizationObjectFromGpu2Cb(d->hRtDevice.handle, &sig);
            if (SUCCEEDED(hrSig))
            {
                d->PendingGpu = TRUE;
                ++d->GpuSubmits;
            }
            else
            {
                EpiLog("SignalFromGpu2 -> 0x%08X", (UINT)hrSig);
            }
        }
        else
        {
            EpiLog("SubmitCommandCb dw=%u -> 0x%08X", sc.CommandLength / 4u, (UINT)hrSub);
        }
    }
    if (WaitForCompletion) { EpiGpuWait(d); }
}

static void EpiGpuEnsureSpace(EPI_UMD_DEVICE* d, UINT NeedDw)
{
    if (d->PendingGpu) { EpiGpuWait(d); }
    if (d->CmdDw + NeedDw > d->CmdCapDw) { EpiGpuFlush(d, TRUE); }
}

static BOOL EpiGpuEmitLinearRange(EPI_UMD_DEVICE* d, BOOL Copy, ULONGLONG DstVa, ULONGLONG SrcVa,
                                  ULONGLONG TotalBytes, ULONG Pattern)
{
    if (d == NULL || !d->GpuReady || DstVa == 0 || (DstVa & 3ULL) != 0 ||
        TotalBytes < 4ULL || (TotalBytes & 3ULL) != 0 ||
        (Copy && (SrcVa == 0 || (SrcVa & 3ULL) != 0)))
    {
        return FALSE;
    }
    const UINT need = Copy ? EPI_UMD_PM4_COPY_CHUNK_DW : EPI_UMD_PM4_FILL_CHUNK_DW;
    ULONGLONG dst = DstVa, src = SrcVa, left = TotalBytes;
    while (left != 0)
    {
        EpiGpuEnsureSpace(d, need);
        EPI_UMD_PM4_BUF buf = { reinterpret_cast<volatile uint32_t*>(d->CmdCpu), d->CmdCapDw, d->CmdDw };
        const UINT done = EpiUmdPm4EmitLinearChunk(&buf, Copy ? true : false, dst, src, left, Pattern);
        if (done == 0) { return FALSE; }
        d->CmdDw = buf.Count;
        dst += done;
        if (Copy) { src += done; }
        left -= done;
    }
    return TRUE;
}

static HRESULT EpiAllocate(EPI_UMD_DEVICE* d, EPI_UMD_RESOURCE* r, const DXGI_DDI_PRIMARY_DESC* Prim, SIZE_T Bytes)
{
    EPI_UMD_ALLOC_DESC a = {};
    a.Magic = EPI_UMD_ALLOC_MAGIC;
    a.Flags = EPI_UMD_ALLOC_CPUVIS | (Prim != NULL ? EPI_UMD_ALLOC_PRIMARY : 0) |
              ((r->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ? EPI_UMD_ALLOC_SHARED : 0);
    a.Width = r->Width;
    a.Height = r->Height;
    a.Pitch = EpiRowPitch(r, 0);
    a.Format = EpiDdiFormat(r->Format);
    a.SourceId = (Prim != NULL) ? Prim->VidPnSourceId : 0;
    if (Prim != NULL)
    {
        a.RefreshRate.Numerator = Prim->ModeDesc.RefreshRate.Numerator;
        a.RefreshRate.Denominator = Prim->ModeDesc.RefreshRate.Denominator;
    }
    a.SizeBytes = (ULONG)((Bytes + 0xFFF) & ~(SIZE_T)0xFFF);

    EPI_UMD_SHARED_DESC sd = { EPI_UMD_SHARED_MAGIC, r->Dim, r->Format, r->Width, r->Height, r->Depth, r->MipLevels,
                               r->ArraySize, r->BindFlags, r->MiscFlags };
    D3DDDI_ALLOCATIONINFO2 ai = {};
    ai.pPrivateDriverData = &a;
    ai.PrivateDriverDataSize = sizeof(a);
    ai.VidPnSourceId = a.SourceId;
    ai.Flags.Primary = (Prim != NULL) ? 1 : 0;
    D3DDDICB_ALLOCATE al = {};
    al.pPrivateDriverData = &sd;
    al.PrivateDriverDataSize = sizeof(sd);
    al.hResource = r->hRt.handle;   // the runtime frees the allocations with the resource (as rosumd)
    al.NumAllocations = 1;
    al.pAllocationInfo2 = &ai;
    HRESULT hr = d->Kt->pfnAllocateCb(d->hRtDevice.handle, &al);
    const LONG n = InterlockedIncrement(&d->Allocations);
    if (FAILED(hr))
    {
        EpiLog("AllocateCb %ux%u fmt %u flags 0x%X size 0x%X -> 0x%08X", r->Width, r->Height, (UINT)r->Format, a.Flags,
               a.SizeBytes, (UINT)hr);
        return hr;
    }
    r->B.hAlloc = ai.hAllocation;
    r->B.hKMResource = al.hKMResource;
    const HRESULT hrRes = EpiMakeResident(d, ai.hAllocation);
    if (d->GpuReady)
    {
        const HRESULT hrMap = EpiMapGpuVa(d, ai.hAllocation, a.SizeBytes, TRUE, &r->B.GpuVa);
        if (FAILED(hrMap)) { EpiLog("MapGpuVa hAlloc 0x%X size 0x%X -> 0x%08X", ai.hAllocation, a.SizeBytes, (UINT)hrMap); }
    }
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = ai.hAllocation;
    hr = d->Kt->pfnLock2Cb(d->hRtDevice.handle, &lk);
    if (n <= 16 || FAILED(hr))
    {
        EpiLog("AllocateCb #%ld %ux%u fmt %u flags 0x%X size 0x%X -> hAlloc 0x%X hKMRes 0x%X gva 0x%llX resident 0x%08X "
               "lock 0x%08X %p", n, r->Width, r->Height, (UINT)r->Format, a.Flags, a.SizeBytes, ai.hAllocation,
               al.hKMResource, (unsigned long long)(r->B.GpuVa ? r->B.GpuVa : ai.GpuVirtualAddress), (UINT)hrRes, (UINT)hr, lk.pData);
    }
    if (FAILED(hr)) { return hr; }
    r->B.Data = static_cast<BYTE*>(lk.pData);
    r->B.Bytes = Bytes;
    r->B.Heap = FALSE;
    // Section 9.21.94: video memory comes back with old contents. Nothing draws yet (no Draw on the CPU device), so
    // start from zero: what is not written shows black instead of noise.
    if (r->B.Data != NULL) { memset(r->B.Data, 0, Bytes); }
    return S_OK;
}

static void EpiCopyRows(BYTE* Dst, UINT DstPitch, SIZE_T DstSlicePitch, const BYTE* Src, UINT SrcPitch,
                        SIZE_T SrcSlicePitch, UINT RowBytes, UINT Rows, UINT Depth)
{
    for (UINT z = 0; z < Depth; ++z)
    {
        for (UINT y = 0; y < Rows; ++y)
        {
            memcpy(Dst + z * DstSlicePitch + (SIZE_T)y * DstPitch, Src + z * SrcSlicePitch + (SIZE_T)y * SrcPitch,
                   RowBytes);
        }
    }
}

// The box of a whole subresource when the DDI passes none.
static D3D10_DDI_BOX EpiFullBox(const EPI_UMD_RESOURCE* r, UINT mip, const D3D10_DDI_BOX* pBox)
{
    if (pBox != NULL) { return *pBox; }
    D3D10_DDI_BOX b;
    b.left = 0;
    b.top = 0;
    b.front = 0;
    b.right = (INT)(r->Dim == D3D10DDIRESOURCE_BUFFER ? r->Width : EpiMipDim(r->Width, mip));
    b.bottom = (INT)(r->Dim == D3D10DDIRESOURCE_BUFFER ? 1 : EpiMipDim(r->Height, mip));
    b.back = (INT)EpiDepth(r, mip);
    return b;
}

static SIZE_T APIENTRY EpiCalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE* c)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(c);
    return sizeof(EPI_UMD_RESOURCE);
}

static void APIENTRY EpiCreateResource(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE* c,
                                       D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRtResource)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* r = static_cast<EPI_UMD_RESOURCE*>(hResource.pDrvPrivate);
    RtlZeroMemory(r, sizeof(*r));
    r->hRt = hRtResource;
    r->Dim = (UINT)c->ResourceDimension;
    r->Format = c->Format;
    r->Width = c->pMipInfoList[0].TexelWidth;
    r->Height = c->pMipInfoList[0].TexelHeight;
    r->Depth = c->pMipInfoList[0].TexelDepth;
    r->MipLevels = c->MipLevels ? c->MipLevels : 1;
    r->ArraySize = c->ArraySize ? c->ArraySize : 1;
    if (r->Dim == D3D10DDIRESOURCE_TEXTURECUBE && (r->ArraySize % 6) != 0) { r->ArraySize *= 6; }
    r->BindFlags = c->BindFlags;
    r->MiscFlags = c->MiscFlags;
    r->Usage = c->Usage;
    r->MapFlags = c->MapFlags;
    r->Primary = (c->pPrimaryDesc != NULL) ? TRUE : FALSE;
    if (r->Dim == D3D10DDIRESOURCE_BUFFER) { r->BlockW = 1; r->BlockBytes = 1; r->Height = r->Depth = 1; }
    else { EpiFormatInfo(r->Format, &r->BlockW, &r->BlockBytes); }
    SIZE_T slice = 0;
    for (UINT m = 0; m < r->MipLevels; ++m) { slice += EpiMipBytes(r, m); }
    r->SliceBytes = slice;
    const SIZE_T bytes = slice * r->ArraySize;

    const BOOL mustKmd = ((r->BindFlags & D3D10_DDI_BIND_PRESENT) || r->Primary ||
                          (r->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)) ? TRUE : FALSE;
    const BOOL wantGpu = (!mustKmd && d->GpuReady && bytes >= 4 && bytes <= (32u * 1024u * 1024u) &&
                          ((r->BindFlags & (D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE)) ||
                           r->Usage == D3D10_DDI_USAGE_STAGING)) ? TRUE : FALSE;
    const BOOL kmd = (mustKmd || wantGpu) ? TRUE : FALSE;
    HRESULT hr = S_OK;
    if (kmd)
    {
        hr = EpiAllocate(d, r, c->pPrimaryDesc, bytes);
        if (FAILED(hr) && wantGpu && !mustKmd)
        {
            // VidMem pressure fallback for non-present/non-shared resources: stay on CPU heap.
            r->B.hAlloc = 0; r->B.hKMResource = 0; r->B.GpuVa = 0;
            r->B.Data = static_cast<BYTE*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1));
            r->B.Bytes = bytes;
            r->B.Heap = TRUE;
            hr = (r->B.Data != NULL) ? S_OK : E_OUTOFMEMORY;
        }
    }
    else
    {
        r->B.Data = static_cast<BYTE*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1));
        r->B.Bytes = bytes;
        r->B.Heap = TRUE;
        if (r->B.Data == NULL) { hr = E_OUTOFMEMORY; }
    }
    const LONG n = InterlockedIncrement(&d->Resources);
    r->Id = n;
    if (n <= 24 || kmd || FAILED(hr))
    {
        EpiLog("CreateResource #%ld dim %u %ux%ux%u mips %u array %u fmt %u bind 0x%X misc 0x%X usage %u map 0x%X "
               "primary %d bytes 0x%IX %s -> 0x%08X", n, r->Dim, r->Width, r->Height, r->Depth, r->MipLevels,
               r->ArraySize, (UINT)r->Format, r->BindFlags, r->MiscFlags, r->Usage, r->MapFlags, r->Primary, bytes,
               kmd ? "kmd" : "sys", (UINT)hr);
    }
    if (FAILED(hr)) { EpiSetError(d, hr); return; }
    r->Magic = EPI_UMD_RES_MAGIC;

    if (c->pInitialDataUP != NULL)
    {
        for (UINT s = 0; s < r->MipLevels * r->ArraySize; ++s)
        {
            const D3D10_DDIARG_SUBRESOURCE_UP& up = c->pInitialDataUP[s];
            SIZE_T off;
            UINT mip;
            if (up.pSysMem == NULL || !EpiSub(r, s, &off, &mip)) { continue; }
            const UINT pitch = EpiRowPitch(r, mip);
            const UINT rows = EpiRows(r, mip);
            EpiCopyRows(r->B.Data + off, pitch, (SIZE_T)pitch * rows, static_cast<const BYTE*>(up.pSysMem),
                        r->Dim == D3D10DDIRESOURCE_BUFFER ? pitch : up.SysMemPitch, up.SysMemSlicePitch, pitch, rows,
                        EpiDepth(r, mip));
        }
        MemoryBarrier();
    }
}

static SIZE_T APIENTRY EpiCalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE* o)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(o);
    return sizeof(EPI_UMD_RESOURCE);
}

static void APIENTRY EpiOpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE* o,
                                     D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRtResource)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* r = static_cast<EPI_UMD_RESOURCE*>(hResource.pDrvPrivate);
    RtlZeroMemory(r, sizeof(*r));
    r->hRt = hRtResource;
    r->Opened = TRUE;
    r->Id = InterlockedIncrement(&g_EpiOpenIds);
    r->MipLevels = 1;
    r->ArraySize = 1;
    const EPI_UMD_SHARED_DESC* sd = static_cast<const EPI_UMD_SHARED_DESC*>(o->pPrivateDriverData);
    if (o->NumAllocations == 1 && o->pOpenAllocationInfo2 != NULL) { r->B.hAlloc = o->pOpenAllocationInfo2[0].hAllocation; }
    if (o->NumAllocations != 1 || sd == NULL || o->PrivateDriverDataSize != sizeof(*sd) ||
        sd->Magic != EPI_UMD_SHARED_MAGIC)
    {
        // Not created by this UMD (for example a GDI / DWM standard allocation, EPI_RES_DESC is 4 bytes): the
        // handle is kept for Present, but there is no CPU view.
        EpiLog("OpenResource O%ld allocations %u priv %u hAlloc 0x%X: not an Epinephrine UMD resource", r->Id,
               o->NumAllocations, o->PrivateDriverDataSize, r->B.hAlloc);
        r->Magic = EPI_UMD_RES_MAGIC;
        return;
    }
    r->Dim = sd->Dim;
    r->Format = sd->Format;
    r->Width = sd->Width;
    r->Height = sd->Height;
    r->Depth = sd->Depth;
    r->MipLevels = sd->MipLevels ? sd->MipLevels : 1;
    r->ArraySize = sd->ArraySize ? sd->ArraySize : 1;
    r->BindFlags = sd->BindFlags;
    r->MiscFlags = sd->MiscFlags;
    if (r->Dim == D3D10DDIRESOURCE_BUFFER) { r->BlockW = 1; r->BlockBytes = 1; }
    else { EpiFormatInfo(r->Format, &r->BlockW, &r->BlockBytes); }
    for (UINT m = 0; m < r->MipLevels; ++m) { r->SliceBytes += EpiMipBytes(r, m); }
    r->B.Bytes = r->SliceBytes * r->ArraySize;
    const HRESULT hrRes = EpiMakeResident(d, r->B.hAlloc);
    if (d->GpuReady && r->B.hAlloc != 0 && r->B.Bytes > 0)
    {
        const ULONG sz = (ULONG)((r->B.Bytes + 0xFFFu) & ~(SIZE_T)0xFFFu);
        (void)EpiMapGpuVa(d, r->B.hAlloc, sz, TRUE, &r->B.GpuVa);
    }
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = r->B.hAlloc;
    const HRESULT hr = d->Kt->pfnLock2Cb(d->hRtDevice.handle, &lk);
    if (SUCCEEDED(hr)) { r->B.Data = static_cast<BYTE*>(lk.pData); }
    EpiLog("OpenResource O%ld hAlloc 0x%X %ux%u fmt %u resident 0x%08X lock 0x%08X", r->Id, r->B.hAlloc, r->Width,
           r->Height, (UINT)r->Format, (UINT)hrRes, (UINT)hr);
    r->Magic = EPI_UMD_RES_MAGIC;
}

static void APIENTRY EpiDestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* r = EpiRes(hResource);
    if (r == NULL) { return; }
    if (d != NULL && d->CurVb == r) { d->CurVb = NULL; d->CurVbStride = 0; d->CurVbOffset = 0; }
    if (d != NULL && d->GpuReady && r->B.GpuVa != 0) { EpiGpuFlush(d, TRUE); }
    if (r->B.Heap) { HeapFree(GetProcessHeap(), 0, r->B.Data); }
    else if (r->B.hAlloc != 0 && r->B.Data != NULL)
    {
        D3DDDICB_UNLOCK2 u = {};
        u.hAllocation = r->B.hAlloc;
        (void)d->Kt->pfnUnlock2Cb(d->hRtDevice.handle, &u);
    }
    // KMD allocations made with hResource are freed by the runtime after this call (rosumd does the same).
    r->Magic = 0;
    r->B.Data = NULL;
    r->B.GpuVa = 0;
}

static void APIENTRY EpiResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Sub,
                                    D3D10_DDI_MAP Type, UINT Flags, D3D10DDI_MAPPED_SUBRESOURCE* m)
{
    UNREFERENCED_PARAMETER(Type);
    UNREFERENCED_PARAMETER(Flags);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* r = EpiRes(hResource);
    if (d != NULL && d->GpuReady && r != NULL && r->B.GpuVa != 0) { EpiGpuFlush(d, TRUE); }
    SIZE_T off;
    UINT mip;
    if (r == NULL || !EpiSub(r, Sub, &off, &mip))
    {
        m->pData = NULL;
        m->RowPitch = 0;
        m->DepthPitch = 0;
        EpiSetError(d, E_INVALIDARG);
        return;
    }
    m->pData = r->B.Data + off;
    m->RowPitch = EpiRowPitch(r, mip);
    m->DepthPitch = m->RowPitch * EpiRows(r, mip);
}

static void APIENTRY EpiResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Sub)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(hResource);
    UNREFERENCED_PARAMETER(Sub);
    MemoryBarrier();
}

static void APIENTRY EpiResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* dst = EpiRes(hDst);
    EPI_UMD_RESOURCE* src = EpiRes(hSrc);
    if (dst != NULL && src != NULL && EpiCopyLogOn())
    {
        EpiLog("Copy %c%ld <- %c%ld %ux%u gva 0x%llX <- 0x%llX", EpiResKind(dst), dst->Id, EpiResKind(src), src->Id,
               dst->Width, dst->Height, (unsigned long long)dst->B.GpuVa, (unsigned long long)src->B.GpuVa);
    }
    if (dst == NULL || src == NULL) { return; }
    const SIZE_T copyBytes = dst->B.Bytes < src->B.Bytes ? dst->B.Bytes : src->B.Bytes;
    if (d != NULL && d->GpuReady && dst->B.GpuVa != 0 && src->B.GpuVa != 0 &&
        copyBytes >= 4 && (copyBytes & 3) == 0 &&
        EpiGpuEmitLinearRange(d, TRUE, dst->B.GpuVa, src->B.GpuVa, copyBytes, 0))
    {
        ++d->GpuCopies;
        return;
    }
    if (d != NULL && d->GpuReady) { EpiGpuFlush(d, TRUE); }
    if (dst->B.Data == NULL || src->B.Data == NULL) { return; }
    memcpy(dst->B.Data, src->B.Data, copyBytes);
    MemoryBarrier();
}

static void APIENTRY EpiResourceCopyRegion(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub, UINT DstX,
                                           UINT DstY, UINT DstZ, D3D10DDI_HRESOURCE hSrc, UINT SrcSub,
                                           const D3D10_DDI_BOX* pBox, UINT CopyFlags)
{
    UNREFERENCED_PARAMETER(CopyFlags);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* dst = EpiRes(hDst);
    EPI_UMD_RESOURCE* src = EpiRes(hSrc);
    SIZE_T dOff, sOff;
    UINT dMip, sMip;
    if (dst == NULL || src == NULL || !EpiSub(dst, DstSub, &dOff, &dMip) || !EpiSub(src, SrcSub, &sOff, &sMip)) { return; }
    const UINT bw = src->BlockW, bb = src->BlockBytes;
    const D3D10_DDI_BOX box = EpiFullBox(src, sMip, pBox);
    if (EpiCopyLogOn())
    {
        EpiLog("CopyRegion %c%ld sub %u at %u,%u <- %c%ld sub %u box %d,%d-%d,%d gva 0x%llX <- 0x%llX", EpiResKind(dst), dst->Id,
               DstSub, DstX, DstY, EpiResKind(src), src->Id, SrcSub, box.left, box.top, box.right, box.bottom,
               (unsigned long long)dst->B.GpuVa, (unsigned long long)src->B.GpuVa);
    }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front) { return; }
    const UINT sPitch = EpiRowPitch(src, sMip), dPitch = EpiRowPitch(dst, dMip);
    const SIZE_T sSlice = (SIZE_T)sPitch * EpiRows(src, sMip), dSlice = (SIZE_T)dPitch * EpiRows(dst, dMip);
    const UINT rowBytes = ((box.right - box.left + bw - 1) / bw) * bb;
    const UINT rows = (src->Dim == D3D10DDIRESOURCE_BUFFER) ? 1 : (box.bottom - box.top + bw - 1) / bw;
    const UINT depth = (UINT)(box.back - box.front);
    const SIZE_T sBase = sOff + (SIZE_T)box.front * sSlice + (SIZE_T)(box.top / bw) * sPitch + (SIZE_T)(box.left / bw) * bb;
    const SIZE_T dBase = dOff + (SIZE_T)DstZ * dSlice + (SIZE_T)(DstY / bw) * dPitch + (SIZE_T)(DstX / bw) * bb;

    if (d != NULL && d->GpuReady && dst->B.GpuVa != 0 && src->B.GpuVa != 0 &&
        rowBytes >= 4 && (rowBytes & 3) == 0 && (sBase & 3) == 0 && (dBase & 3) == 0 &&
        (sPitch & 3) == 0 && (dPitch & 3) == 0 && (sSlice & 3) == 0 && (dSlice & 3) == 0)
    {
        BOOL ok = TRUE;
        if (depth == 1 && rowBytes == sPitch && rowBytes == dPitch)
        {
            ok = EpiGpuEmitLinearRange(d, TRUE, dst->B.GpuVa + dBase, src->B.GpuVa + sBase,
                                       (ULONGLONG)rowBytes * rows, 0);
        }
        else
        {
            for (UINT z = 0; ok && z < depth; ++z)
            {
                for (UINT y = 0; ok && y < rows; ++y)
                {
                    const ULONGLONG dv = dst->B.GpuVa + dBase + (ULONGLONG)z * dSlice + (ULONGLONG)y * dPitch;
                    const ULONGLONG sv = src->B.GpuVa + sBase + (ULONGLONG)z * sSlice + (ULONGLONG)y * sPitch;
                    ok = EpiGpuEmitLinearRange(d, TRUE, dv, sv, rowBytes, 0);
                }
            }
        }
        if (ok) { ++d->GpuCopies; return; }
    }
    if (d != NULL && d->GpuReady) { EpiGpuFlush(d, TRUE); }
    if (dst->B.Data == NULL || src->B.Data == NULL) { return; }
    EpiCopyRows(dst->B.Data + dBase, dPitch, dSlice, src->B.Data + sBase, sPitch, sSlice, rowBytes, rows, depth);
    MemoryBarrier();
}

static void APIENTRY EpiResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT DstSub,
                                                    const D3D10_DDI_BOX* pBox, const VOID* pSys, UINT RowPitch,
                                                    UINT DepthPitch, UINT CopyFlags)
{
    UNREFERENCED_PARAMETER(CopyFlags);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RESOURCE* r = EpiRes(hDst);
    if (d != NULL && d->GpuReady && r != NULL && r->B.GpuVa != 0) { EpiGpuFlush(d, TRUE); }
    SIZE_T off;
    UINT mip;
    if (r == NULL || pSys == NULL || !EpiSub(r, DstSub, &off, &mip)) { return; }
    const UINT bw = r->BlockW, bb = r->BlockBytes;
    const D3D10_DDI_BOX box = EpiFullBox(r, mip, pBox);
    if (r->Dim != D3D10DDIRESOURCE_BUFFER && EpiCopyLogOn())
    {
        EpiLog("UpdateSubresourceUP %c%ld %ux%u sub %u box %d,%d-%d,%d pitch %u data %p", EpiResKind(r), r->Id, r->Width,
               r->Height, DstSub, box.left, box.top, box.right, box.bottom, RowPitch, r->B.Data);
    }
    if (r->B.Data == NULL) { return; }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front) { return; }
    const UINT pitch = EpiRowPitch(r, mip);
    const SIZE_T slice = (SIZE_T)pitch * EpiRows(r, mip);
    const UINT rowBytes = ((box.right - box.left + bw - 1) / bw) * bb;
    const UINT rows = (r->Dim == D3D10DDIRESOURCE_BUFFER) ? 1 : (box.bottom - box.top + bw - 1) / bw;
    BYTE* t = r->B.Data + off + (SIZE_T)box.front * slice + (SIZE_T)(box.top / bw) * pitch + (SIZE_T)(box.left / bw) * bb;
    EpiCopyRows(t, pitch, slice, static_cast<const BYTE*>(pSys), r->Dim == D3D10DDIRESOURCE_BUFFER ? rowBytes : RowPitch,
                DepthPitch, rowBytes, rows, box.back - box.front);
    MemoryBarrier();
}

static SIZE_T APIENTRY EpiCalcPrivateRtvSize(D3D10DDI_HDEVICE hDevice, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW* c)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(c);
    return sizeof(EPI_UMD_RTV);
}

static void APIENTRY EpiCreateRtv(D3D10DDI_HDEVICE hDevice, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW* c,
                                  D3D10DDI_HRENDERTARGETVIEW hView, D3D10DDI_HRTRENDERTARGETVIEW hRtView)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(hRtView);
    EPI_UMD_RTV* v = static_cast<EPI_UMD_RTV*>(hView.pDrvPrivate);
    RtlZeroMemory(v, sizeof(*v));
    v->Magic = EPI_UMD_RTV_MAGIC;
    v->Res = EpiRes(c->hDrvResource);
    v->Format = c->Format;
    v->Slices = 1;
    switch (c->ResourceDimension)
    {
    case D3D10DDIRESOURCE_TEXTURE1D:
        v->Mip = c->Tex1D.MipSlice; v->FirstSlice = c->Tex1D.FirstArraySlice; v->Slices = c->Tex1D.ArraySize; break;
    case D3D10DDIRESOURCE_TEXTURE2D:
        v->Mip = c->Tex2D.MipSlice; v->FirstSlice = c->Tex2D.FirstArraySlice; v->Slices = c->Tex2D.ArraySize; break;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        v->Mip = c->TexCube.MipSlice; v->FirstSlice = c->TexCube.FirstArraySlice; v->Slices = c->TexCube.ArraySize; break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        v->Mip = c->Tex3D.MipSlice; break;
    default:
        v->Res = NULL; break;   // buffer RTVs are not cleared by the CPU path
    }
}

static void APIENTRY EpiDestroyRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    EPI_UMD_RTV* v = static_cast<EPI_UMD_RTV*>(hView.pDrvPrivate);
    if (d != NULL && d->CurRtv == v) { d->CurRtv = NULL; }
    if (v != NULL) { v->Magic = 0; }
}

static BYTE EpiUnorm8(FLOAT f)
{
    f = f < 0.f ? 0.f : (f > 1.f ? 1.f : f);
    return (BYTE)(f * 255.f + 0.5f);
}

// One texel of the clear colour; FALSE for formats the CPU path does not clear (sRGB is written as UNORM).
static BOOL EpiPackColor(DXGI_FORMAT f, const FLOAT c[4], BYTE* Out, UINT* Size)
{
    switch (f)
    {
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        Out[0] = EpiUnorm8(c[2]); Out[1] = EpiUnorm8(c[1]); Out[2] = EpiUnorm8(c[0]); Out[3] = EpiUnorm8(c[3]);
        *Size = 4;
        return TRUE;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        Out[0] = EpiUnorm8(c[0]); Out[1] = EpiUnorm8(c[1]); Out[2] = EpiUnorm8(c[2]); Out[3] = EpiUnorm8(c[3]);
        *Size = 4;
        return TRUE;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        memcpy(Out, c, 16);
        *Size = 16;
        return TRUE;
    case DXGI_FORMAT_R32_FLOAT:
        memcpy(Out, c, 4);
        *Size = 4;
        return TRUE;
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_A8_UNORM:
        Out[0] = EpiUnorm8(f == DXGI_FORMAT_A8_UNORM ? c[3] : c[0]);
        *Size = 1;
        return TRUE;
    default:
        return FALSE;
    }
}

static void APIENTRY EpiClearRtv(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView, FLOAT Color[4])
{
    static volatile LONG s_Logged;
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    const EPI_UMD_RTV* v = static_cast<const EPI_UMD_RTV*>(hView.pDrvPrivate);
    if (v == NULL || v->Magic != EPI_UMD_RTV_MAGIC || v->Res == NULL || v->Res->Magic != EPI_UMD_RES_MAGIC) { return; }
    EPI_UMD_RESOURCE* r = v->Res;
    if (EpiCopyLogOn())
    {
        EpiLog("ClearRtv %c%ld %ux%u fmt %u color %.2f %.2f %.2f %.2f gva 0x%llX", EpiResKind(r), r->Id, r->Width, r->Height,
               (UINT)v->Format, Color[0], Color[1], Color[2], Color[3], (unsigned long long)r->B.GpuVa);
    }
    BYTE texel[16];
    UINT size = 0;
    if (!EpiPackColor(v->Format, Color, texel, &size) || size != r->BlockBytes || r->BlockW != 1)
    {
        if (InterlockedIncrement(&s_Logged) <= 4) { EpiLog("ClearRenderTargetView fmt %u not handled", (UINT)v->Format); }
        return;
    }
    if (d != NULL && d->GpuReady && r->B.GpuVa != 0 && size == 4)
    {
        ULONG pat = 0;
        memcpy(&pat, texel, 4);
        BOOL ok = TRUE;
        for (UINT s = 0; ok && s < v->Slices; ++s)
        {
            SIZE_T off;
            UINT mip;
            if (!EpiSub(r, (v->FirstSlice + s) * r->MipLevels + v->Mip, &off, &mip)) { ok = FALSE; break; }
            const ULONGLONG sliceBytes = (ULONGLONG)EpiRowPitch(r, mip) * EpiRows(r, mip) * EpiDepth(r, mip);
            ok = EpiGpuEmitLinearRange(d, FALSE, r->B.GpuVa + off, 0, sliceBytes, pat);
        }
        if (ok) { ++d->GpuClears; return; }
    }
    if (d != NULL && d->GpuReady) { EpiGpuFlush(d, TRUE); }
    if (r->B.Data == NULL) { return; }
    for (UINT s = 0; s < v->Slices; ++s)
    {
        SIZE_T off;
        UINT mip;
        if (!EpiSub(r, (v->FirstSlice + s) * r->MipLevels + v->Mip, &off, &mip)) { break; }
        const UINT w = EpiMipDim(r->Width, mip), pitch = EpiRowPitch(r, mip), rows = EpiRows(r, mip) * EpiDepth(r, mip);
        BYTE* row0 = r->B.Data + off;
        for (UINT x = 0; x < w; ++x) { memcpy(row0 + (SIZE_T)x * size, texel, size); }
        for (UINT y = 1; y < rows; ++y) { memcpy(row0 + (SIZE_T)y * pitch, row0, (SIZE_T)w * size); }
    }
    MemoryBarrier();
}

static BOOL APIENTRY EpiFlush20(D3D10DDI_HDEVICE hDevice, UINT ContextType, UINT Flags)
{
    UNREFERENCED_PARAMETER(ContextType);
    UNREFERENCED_PARAMETER(Flags);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL && d->GpuReady) { EpiGpuFlush(d, FALSE); }
    return TRUE;
}

// ---- W-6a: Minimal 3D pipeline state tracking & GPU TRILIST Draw ----

static const UINT EPI_UMD_3D_VS_OFF    = 0x000u; // 128 B
static const UINT EPI_UMD_3D_FS_OFF    = 0x080u; // 128 B
static const UINT EPI_UMD_3D_FLUSH_OFF = 0x100u; // 4 B scratch for PC_CCU_FLUSH_COLOR_TS
static const UINT EPI_UMD_3D_VB_OFF    = 0x200u; // 3584 B staging VB (up to 111 verts x 32 B)
static const UINT EPI_UMD_3D_MAX_VERTS = 111u;

static void APIENTRY EpiSetRenderTargets20(
    D3D10DDI_HDEVICE hDevice, const D3D10DDI_HRENDERTARGETVIEW* pRtv, UINT NumRTVs, UINT ClearSlots,
    D3D10DDI_HDEPTHSTENCILVIEW hDsv, const D3D11DDI_HUNORDEREDACCESSVIEW* pUav, const UINT* pInitialCounts,
    UINT UavStartSlot, UINT NumUavs, UINT UavRangeStart, UINT UavRangeSize)
{
    UNREFERENCED_PARAMETER(ClearSlots);
    UNREFERENCED_PARAMETER(hDsv);
    UNREFERENCED_PARAMETER(pUav);
    UNREFERENCED_PARAMETER(pInitialCounts);
    UNREFERENCED_PARAMETER(UavStartSlot);
    UNREFERENCED_PARAMETER(NumUavs);
    UNREFERENCED_PARAMETER(UavRangeStart);
    UNREFERENCED_PARAMETER(UavRangeSize);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL)
    {
        d->CurRtv = (NumRTVs > 0 && pRtv != NULL) ? pRtv[0].pDrvPrivate : NULL;
    }
    EPI_HIT(hDevice, SetRenderTargets);
}

static void APIENTRY EpiSetViewports20(D3D10DDI_HDEVICE hDevice, UINT NumViewports, UINT ClearViewports,
                                       const D3D10_DDI_VIEWPORT* pViewports)
{
    UNREFERENCED_PARAMETER(ClearViewports);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL)
    {
        if (NumViewports > 0 && pViewports != NULL)
        {
            d->CurViewport = pViewports[0];
            d->HasViewport = TRUE;
        }
        else
        {
            d->HasViewport = FALSE;
        }
    }
    EPI_HIT(hDevice, SetViewports);
}

static void APIENTRY EpiSetScissorRects20(D3D10DDI_HDEVICE hDevice, UINT NumRects, UINT ClearRects,
                                          const D3D10_DDI_RECT* pRects)
{
    UNREFERENCED_PARAMETER(ClearRects);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL)
    {
        if (NumRects > 0 && pRects != NULL)
        {
            d->CurScissor = pRects[0];
            d->HasScissor = TRUE;
        }
        else
        {
            d->HasScissor = FALSE;
        }
    }
    EPI_HIT(hDevice, SetScissorRects);
}

static void APIENTRY EpiIaSetTopology20(D3D10DDI_HDEVICE hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY Topology)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL) { d->CurTopology = Topology; }
    EPI_HIT(hDevice, IaSetTopology);
}

static void APIENTRY EpiIaSetVertexBuffers20(D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumBuffers,
                                             const D3D10DDI_HRESOURCE* pBuffers, const UINT* pStrides,
                                             const UINT* pOffsets)
{
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d != NULL && StartSlot == 0 && NumBuffers > 0 && pBuffers != NULL && pStrides != NULL && pOffsets != NULL)
    {
        d->CurVb = EpiRes(pBuffers[0]);
        d->CurVbStride = pStrides[0];
        d->CurVbOffset = pOffsets[0];
    }
    EPI_HIT(hDevice, IaSetVertexBuffers);
}

static BOOL EpiIsBgraFormat(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           f == DXGI_FORMAT_B8G8R8A8_TYPELESS || f == DXGI_FORMAT_B8G8R8X8_UNORM ||
           f == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_TYPELESS;
}

static BOOL EpiIsRgbaFormat(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           f == DXGI_FORMAT_R8G8B8A8_TYPELESS;
}

static void APIENTRY EpiDraw20(D3D10DDI_HDEVICE hDevice, UINT VertexCount, UINT StartVertexLocation)
{
    EPI_HIT(hDevice, Draw);
    EPI_UMD_DEVICE* d = EpiDev(hDevice);
    if (d == NULL || !d->GpuReady || !d->Gpu3dReady || d->Gpu3dCpu == NULL || d->Gpu3dVa == 0) { return; }
    if (d->CurTopology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST) { return; }
    if (VertexCount < 3u || (VertexCount % 3u) != 0 || VertexCount > EPI_UMD_3D_MAX_VERTS) { return; }

    EPI_UMD_RTV* rtv = static_cast<EPI_UMD_RTV*>(d->CurRtv);
    if (rtv == NULL || rtv->Magic != EPI_UMD_RTV_MAGIC || rtv->Res == NULL || rtv->Res->Magic != EPI_UMD_RES_MAGIC)
    {
        return;
    }
    const BOOL bgra = EpiIsBgraFormat(rtv->Format);
    const BOOL rgba = EpiIsRgbaFormat(rtv->Format);
    if (!bgra && !rgba) { return; }

    EPI_UMD_RESOURCE* rt = rtv->Res;
    if (rt->B.GpuVa == 0 || rt->BlockW != 1u || rt->BlockBytes != 4u) { return; }
    SIZE_T rtOff = 0;
    UINT rtMip = 0;
    if (!EpiSub(rt, rtv->FirstSlice * rt->MipLevels + rtv->Mip, &rtOff, &rtMip)) { return; }
    const UINT rtW = EpiMipDim(rt->Width, rtMip);
    const UINT rtH = EpiMipDim(rt->Height, rtMip);
    const UINT rtPitch = EpiRowPitch(rt, rtMip);
    const ULONGLONG rtVa = rt->B.GpuVa + rtOff;
    if (rtW < 16u || rtH < 16u || (rtPitch & 63u) != 0 || (rtVa & 63ULL) != 0) { return; }

    EPI_UMD_RESOURCE* vb = static_cast<EPI_UMD_RESOURCE*>(d->CurVb);
    if (vb == NULL || vb->Magic != EPI_UMD_RES_MAGIC || vb->B.Data == NULL || d->CurVbStride != 32u) { return; }
    const SIZE_T vbStart = (SIZE_T)d->CurVbOffset + (SIZE_T)StartVertexLocation * 32u;
    const SIZE_T vbBytes = (SIZE_T)VertexCount * 32u;
    if (vbStart > vb->B.Bytes || vbBytes > vb->B.Bytes - vbStart) { return; }

    // Wait if a previous 3D draw still owns the staging VB slot.
    if (d->Gpu3dVbDirty) { EpiGpuFlush(d, TRUE); }
    EpiGpuEnsureSpace(d, EPI_UMD_PM4_TRI3D_DW);

    // Viewport transform (NDC [-1, 1] -> pixel coords) + optional RGBA->BGRA color swizzle.
    const FLOAT vpX = (d->HasViewport && d->CurViewport.Width > 0.f && d->CurViewport.Height > 0.f) ? d->CurViewport.TopLeftX : 0.f;
    const FLOAT vpY = (d->HasViewport && d->CurViewport.Width > 0.f && d->CurViewport.Height > 0.f) ? d->CurViewport.TopLeftY : 0.f;
    const FLOAT vpW = (d->HasViewport && d->CurViewport.Width > 0.f && d->CurViewport.Height > 0.f) ? d->CurViewport.Width : (FLOAT)rtW;
    const FLOAT vpH = (d->HasViewport && d->CurViewport.Width > 0.f && d->CurViewport.Height > 0.f) ? d->CurViewport.Height : (FLOAT)rtH;

    const FLOAT* srcV = reinterpret_cast<const FLOAT*>(vb->B.Data + vbStart);
    volatile FLOAT* dstV = reinterpret_cast<volatile FLOAT*>(reinterpret_cast<volatile BYTE*>(d->Gpu3dCpu) + EPI_UMD_3D_VB_OFF);
    for (UINT i = 0; i < VertexCount; ++i)
    {
        const FLOAT* s = srcV + i * 8u;
        volatile FLOAT* t = dstV + i * 8u;
        const FLOAT invW = (s[3] != 0.f) ? (1.0f / s[3]) : 1.0f;
        const FLOAT nx = s[0] * invW;
        const FLOAT ny = s[1] * invW;
        t[0] = vpX + (nx + 1.0f) * 0.5f * vpW;
        t[1] = vpY + (1.0f - ny) * 0.5f * vpH;
        t[2] = 0.0f;
        t[3] = 1.0f;
        if (bgra)
        {
            t[4] = s[6]; // B
            t[5] = s[5]; // G
            t[6] = s[4]; // R
            t[7] = s[7]; // A
        }
        else
        {
            t[4] = s[4];
            t[5] = s[5];
            t[6] = s[6];
            t[7] = s[7];
        }
    }
    MemoryBarrier();

    LONG scL = 0, scT = 0, scR = (LONG)rtW, scB = (LONG)rtH;
    if (d->HasScissor)
    {
        if (d->CurScissor.left > scL) { scL = d->CurScissor.left; }
        if (d->CurScissor.top > scT) { scT = d->CurScissor.top; }
        if (d->CurScissor.right < scR) { scR = d->CurScissor.right; }
        if (d->CurScissor.bottom < scB) { scB = d->CurScissor.bottom; }
    }
    if (scL >= scR || scT >= scB) { return; }

    EPI_UMD_3D_DRAW_DESC dd = {};
    dd.VsVa = d->Gpu3dVa + EPI_UMD_3D_VS_OFF;
    dd.FsVa = d->Gpu3dVa + EPI_UMD_3D_FS_OFF;
    dd.VbVa = d->Gpu3dVa + EPI_UMD_3D_VB_OFF;
    dd.RtVa = rtVa;
    dd.FlushVa = d->Gpu3dVa + EPI_UMD_3D_FLUSH_OFF;
    dd.VbBytes = (UINT)vbBytes;
    dd.VertexCount = VertexCount;
    dd.RtPitchBytes = rtPitch;
    dd.ScissorMinX = (UINT)scL;
    dd.ScissorMinY = (UINT)scT;
    dd.ScissorMaxX = (UINT)scR;
    dd.ScissorMaxY = (UINT)scB;

    EPI_UMD_PM4_BUF buf = { reinterpret_cast<volatile uint32_t*>(d->CmdCpu), d->CmdCapDw, d->CmdDw };
    if (EpiUmdPm4EmitTri3d(&buf, &dd))
    {
        const UINT emitted = buf.Count - d->CmdDw;
        d->CmdDw = buf.Count;
        d->Gpu3dVbDirty = TRUE;
        const LONG n = InterlockedIncrement(&d->GpuDraws);
        if (n <= 16)
        {
            EpiLog("Draw3D #%ld verts=%u rt=%c%ld %ux%u pitch=%u rtVa=0x%llX vbVa=0x%llX dw=%u",
                   n, VertexCount, EpiResKind(rt), rt->Id, rtW, rtH, rtPitch,
                   (unsigned long long)rtVa, (unsigned long long)dd.VbVa, emitted);
        }
    }
}

// ---- DXGI 1.4 ----

static EPI_UMD_DEVICE* EpiDevX(DXGI_DDI_HDEVICE h) { return reinterpret_cast<EPI_UMD_DEVICE*>(h); }

static HRESULT EpiPresentOne(EPI_UMD_DEVICE* d, EPI_UMD_RESOURCE* Src, DXGI_DDI_HRESOURCE hDst, void* Ctx,
                             DXGI_DDI_PRESENT_FLAGS Flags)
{
    static volatile LONG s_Count;
    const LONG n = InterlockedIncrement(&s_Count);
    EPI_UMD_RESOURCE* dst = (hDst != 0) ? EpiResX(hDst) : NULL;
    if (Src == NULL || Src->B.hAlloc == 0 || d->hContext == NULL)
    {
        if (n <= 8)
        {
            EpiLog("Present #%ld flags 0x%X: no allocation (src %p ctx %p) -> skipped", n, Flags.Value, Src, d->hContext);
        }
        return S_OK;
    }
    if (d->GpuReady) { EpiGpuFlush(d, TRUE); }
    DXGIDDICB_PRESENT a = {};
    a.hSrcAllocation = Src->B.hAlloc;
    a.hDstAllocation = (dst != NULL) ? dst->B.hAlloc : 0;
    a.pDXGIContext = Ctx;
    a.hContext = d->hContext;
    const HRESULT hr = d->Dxgi->pfnPresentCb(d->hRtDevice.handle, &a);
    if (n <= 16 || FAILED(hr))
    {
        EpiLog("Present #%ld flags 0x%X src %c%ld 0x%X (primary %d) dst 0x%X -> 0x%08X", n, Flags.Value, EpiResKind(Src),
               Src->Id, a.hSrcAllocation, Src->Primary, a.hDstAllocation, (UINT)hr);
    }
    return hr;
}

static HRESULT APIENTRY EpiDxgiPresent(DXGI_DDI_ARG_PRESENT* p)
{
    static volatile LONG s_N;
    if (InterlockedIncrement(&s_N) <= 64)
    {   // Section 9.21.94: which DDI the LogonUI double presents come from
        EpiLog("DXGI Present src %p dst %p flags 0x%X interval %u", (void*)p->hSurfaceToPresent, (void*)p->hDstResource,
               p->Flags.Value, (UINT)p->FlipInterval);
    }
    return EpiPresentOne(EpiDevX(p->hDevice), EpiResX(p->hSurfaceToPresent), p->hDstResource, p->pDXGIContext, p->Flags);
}

static HRESULT APIENTRY EpiDxgiPresent1(DXGI_DDI_ARG_PRESENT1* p)
{
    EPI_UMD_DEVICE* d = EpiDevX(p->hDevice);
    static volatile LONG s_N;
    if (InterlockedIncrement(&s_N) <= 64)
    {
        EpiLog("DXGI Present1 surfaces %u src0 %p dst %p flags 0x%X interval %u dirty %u", p->SurfacesToPresent,
               p->SurfacesToPresent ? (void*)p->phSurfacesToPresent[0].hSurface : NULL, (void*)p->hDstResource, p->Flags.Value,
               (UINT)p->FlipInterval, p->DirtyRects);
    }
    // Section 9.21.94: DXGIDDICB_PRESENT takes one source allocation (more only through the LDA broadcast fields).
    // v118: LogonUI sends SurfacesToPresent 2; presenting each with its own PresentCb made the kernel refuse the
    // second (0xC0000001) and D3D11 removed the device. Only the first surface is presented.
    if (p->SurfacesToPresent > 0)
    {
        const HRESULT hr = EpiPresentOne(d, EpiResX(p->phSurfacesToPresent[0].hSurface), p->hDstResource,
                                         p->pDXGIContext, p->Flags);
        if (FAILED(hr)) { return hr; }
    }
    p->BackBufferMultiplicity = 1;
    return S_OK;
}

// Section 9.21.93: DWM sets its swap chain primary as the scanout surface before it flips. The v115 stub returned
// S_OK without telling the kernel, so dxgkrnl never sent DWM's flips to the KMD (one SetVidPnSourceAddress, from CDD)
// and DXGI's present statistics failed with DEVICE_REMOVED.
static HRESULT APIENTRY EpiDxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* p)
{
    EPI_UMD_DEVICE* d = EpiDevX(p->hDevice);
    EPI_UMD_RESOURCE* r = EpiResX(p->hResource);
    if (r == NULL || r->B.hAlloc == 0) { EpiLog("SetDisplayMode: no allocation -> E_INVALIDARG"); return E_INVALIDARG; }
    D3DDDICB_SETDISPLAYMODE a = {};
    a.hPrimaryAllocation = r->B.hAlloc;
    const HRESULT hr = d->Kt->pfnSetDisplayModeCb(d->hRtDevice.handle, &a);
    EpiLog("SetDisplayMode hAlloc 0x%X sub %u (primary %d) -> 0x%08X attr 0x%X", a.hPrimaryAllocation,
           p->SubResourceIndex, r->Primary, (UINT)hr, a.PrivateDriverFormatAttribute);
    return hr;
}

// "0 <= 1, 1 <= 2, ...": resource i takes the body of resource i + 1, the last one takes the first (rosumd rotates
// the KMD handles the same way).
static HRESULT APIENTRY EpiDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES* p)
{
    static volatile LONG s_N;
    if (InterlockedIncrement(&s_N) <= 64)
    {
        EpiLog("DXGI Rotate %u: %p %p", p->Resources, p->Resources > 0 ? (void*)p->pResources[0] : NULL,
               p->Resources > 1 ? (void*)p->pResources[1] : NULL);
    }
    if (p->Resources < 2) { return S_OK; }
    for (UINT i = 0; i < p->Resources; ++i)
    {
        if (EpiResX(p->pResources[i]) == NULL) { return E_INVALIDARG; }
    }
    const EPI_UMD_BODY keep = EpiResX(p->pResources[0])->B;
    for (UINT i = 0; i + 1 < p->Resources; ++i) { EpiResX(p->pResources[i])->B = EpiResX(p->pResources[i + 1])->B; }
    EpiResX(p->pResources[p->Resources - 1])->B = keep;
    return S_OK;
}

// The device's virtual context and paging queue (section 9.21.90: GpuMmu devices use SubmitCommandCb and an explicit
// residency list, not RenderCb with allocation / patch lists).
static void EpiCreateContext20(EPI_UMD_DEVICE* d)
{
    D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL cc = {};
    cc.NodeOrdinal = 0;
    cc.EngineAffinity = 1;
    cc.ContextTypeFlags = D3DWDDM2_0DDI_CONTEXTTYPE_3D;
    const HRESULT hr = d->Um20->pfnCreateContextVirtualCb(d->hRtCoreLayer, &cc);
    d->hContext = SUCCEEDED(hr) ? cc.hContext : NULL;
    D3DDDICB_CREATEPAGINGQUEUE pq = {};
    pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    const HRESULT hrPq = d->Kt->pfnCreatePagingQueueCb(d->hRtDevice.handle, &pq);
    if (SUCCEEDED(hrPq))
    {
        d->hPagingQueue = pq.hPagingQueue;
        d->hPagingFence = pq.hSyncObject;
    }
    EpiLog("CreateContextVirtual -> 0x%08X hContext %p; CreatePagingQueue -> 0x%08X queue 0x%X fence 0x%X", (UINT)hr,
           d->hContext, (UINT)hrPq, d->hPagingQueue, d->hPagingFence);
    if (g_Cfg.GpuRender != 0 && d->hContext != NULL && d->hPagingQueue != 0 &&
        d->Kt->pfnSubmitCommandCb != NULL && d->Kt->pfnMapGpuVirtualAddressCb != NULL &&
        d->Kt->pfnCreateSynchronizationObject2Cb != NULL && d->Kt->pfnSignalSynchronizationObjectFromGpu2Cb != NULL)
    {
        D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 cso = {};
        cso.Info.Type = D3DDDI_MONITORED_FENCE;
        cso.Info.MonitoredFence.InitialFenceValue = 0;
        const HRESULT hrFence = d->Kt->pfnCreateSynchronizationObject2Cb(d->hRtDevice.handle, &cso);
        if (SUCCEEDED(hrFence))
        {
            d->hRenderFence = cso.hSyncObject;
            EPI_UMD_ALLOC_DESC a = {};
            a.Magic = EPI_UMD_ALLOC_MAGIC;
            a.Flags = EPI_UMD_ALLOC_CPUVIS;
            a.Width = 1024;
            a.Height = 16;
            a.Pitch = 4096;
            a.Format = D3DDDIFMT_A8R8G8B8;
            a.SizeBytes = 65536;
            D3DDDI_ALLOCATIONINFO2 ai = {};
            ai.pPrivateDriverData = &a;
            ai.PrivateDriverDataSize = sizeof(a);
            D3DDDICB_ALLOCATE al = {};
            al.NumAllocations = 1;
            al.pAllocationInfo2 = &ai;
            const HRESULT hrAl = d->Kt->pfnAllocateCb(d->hRtDevice.handle, &al);
            if (SUCCEEDED(hrAl))
            {
                d->hCmdAlloc = ai.hAllocation;
                const HRESULT hrR = EpiMakeResident(d, d->hCmdAlloc);
                const HRESULT hrM = SUCCEEDED(hrR) ? EpiMapGpuVa(d, d->hCmdAlloc, a.SizeBytes, FALSE, &d->CmdGpuVa) : hrR;
                D3DDDICB_LOCK2 lk = {};
                lk.hAllocation = d->hCmdAlloc;
                const HRESULT hrL = SUCCEEDED(hrM) ? d->Kt->pfnLock2Cb(d->hRtDevice.handle, &lk) : hrM;
                if (SUCCEEDED(hrL) && d->CmdGpuVa != 0 && lk.pData != NULL)
                {
                    d->CmdCpu = static_cast<volatile ULONG*>(lk.pData);
                    d->CmdCapDw = a.SizeBytes / 4u;
                    d->CmdDw = 0;
                    d->GpuReady = TRUE;
                    EpiLog("GpuRender READY cmdAlloc=0x%X cmdVa=0x%llX fence=0x%X", d->hCmdAlloc,
                           (unsigned long long)d->CmdGpuVa, d->hRenderFence);
                    if (g_Cfg.Gpu3d != 0)
                    {
                        EPI_UMD_ALLOC_DESC a3 = {};
                        a3.Magic = EPI_UMD_ALLOC_MAGIC;
                        a3.Flags = EPI_UMD_ALLOC_CPUVIS;
                        a3.Width = 1024;
                        a3.Height = 1;
                        a3.Pitch = 4096;
                        a3.Format = D3DDDIFMT_A8R8G8B8;
                        a3.SizeBytes = 4096;
                        D3DDDI_ALLOCATIONINFO2 ai3 = {};
                        ai3.pPrivateDriverData = &a3;
                        ai3.PrivateDriverDataSize = sizeof(a3);
                        D3DDDICB_ALLOCATE al3 = {};
                        al3.NumAllocations = 1;
                        al3.pAllocationInfo2 = &ai3;
                        const HRESULT hrA3 = d->Kt->pfnAllocateCb(d->hRtDevice.handle, &al3);
                        if (SUCCEEDED(hrA3))
                        {
                            d->h3dAlloc = ai3.hAllocation;
                            const HRESULT hrR3 = EpiMakeResident(d, d->h3dAlloc);
                            const HRESULT hrM3 = SUCCEEDED(hrR3) ? EpiMapGpuVa(d, d->h3dAlloc, a3.SizeBytes, TRUE, &d->Gpu3dVa) : hrR3;
                            D3DDDICB_LOCK2 lk3 = {};
                            lk3.hAllocation = d->h3dAlloc;
                            const HRESULT hrL3 = SUCCEEDED(hrM3) ? d->Kt->pfnLock2Cb(d->hRtDevice.handle, &lk3) : hrM3;
                            if (SUCCEEDED(hrL3) && d->Gpu3dVa != 0 && (d->Gpu3dVa & 127ULL) == 0 && lk3.pData != NULL)
                            {
                                d->Gpu3dCpu = static_cast<volatile ULONG*>(lk3.pData);
                                for (UINT i = 0; i < 32u; ++i)
                                {
                                    d->Gpu3dCpu[EPI_UMD_3D_VS_OFF / 4u + i] = EPI_UMD_3D_VS_WORDS[i];
                                    d->Gpu3dCpu[EPI_UMD_3D_FS_OFF / 4u + i] = EPI_UMD_3D_FS_WORDS[i];
                                }
                                d->Gpu3dCpu[EPI_UMD_3D_FLUSH_OFF / 4u] = 0u;
                                MemoryBarrier();
                                d->Gpu3dReady = TRUE;
                                EpiLog("Gpu3d READY alloc=0x%X va=0x%llX", d->h3dAlloc, (unsigned long long)d->Gpu3dVa);
                            }
                            else
                            {
                                EpiLog("Gpu3d setup failed res=0x%08X map=0x%08X lock=0x%08X", (UINT)hrR3, (UINT)hrM3, (UINT)hrL3);
                            }
                        }
                        else
                        {
                            EpiLog("Gpu3d AllocateCb -> 0x%08X", (UINT)hrA3);
                        }
                    }
                }
                else
                {
                    EpiLog("GpuRender cmd setup failed res=0x%08X map=0x%08X lock=0x%08X", (UINT)hrR, (UINT)hrM, (UINT)hrL);
                }
            }
            else
            {
                EpiLog("GpuRender cmd AllocateCb -> 0x%08X", (UINT)hrAl);
            }
        }
        else
        {
            EpiLog("GpuRender CreateSyncObject2 -> 0x%08X", (UINT)hrFence);
        }
    }
}

static void EpiDestroyContext20(EPI_UMD_DEVICE* d)
{
    if (d->GpuReady) { EpiGpuFlush(d, TRUE); d->GpuReady = FALSE; }
    d->Gpu3dReady = FALSE;
    if (d->h3dAlloc != 0)
    {
        if (d->Gpu3dCpu != NULL)
        {
            D3DDDICB_UNLOCK2 ul = {};
            ul.hAllocation = d->h3dAlloc;
            (void)d->Kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
            d->Gpu3dCpu = NULL;
        }
        if (d->Kt->pfnEvictCb != NULL)
        {
            D3DDDICB_EVICT ev = {};
            ev.NumAllocations = 1;
            ev.AllocationList = &d->h3dAlloc;
            (void)d->Kt->pfnEvictCb(d->hRtDevice.handle, &ev);
        }
        if (d->Kt->pfnDeallocate2Cb != NULL)
        {
            D3DDDICB_DEALLOCATE2 da = {};
            da.NumAllocations = 1;
            da.HandleList = &d->h3dAlloc;
            (void)d->Kt->pfnDeallocate2Cb(d->hRtDevice.handle, &da);
        }
        d->h3dAlloc = 0;
        d->Gpu3dVa = 0;
    }
    if (d->hCmdAlloc != 0)
    {
        if (d->CmdCpu != NULL)
        {
            D3DDDICB_UNLOCK2 ul = {};
            ul.hAllocation = d->hCmdAlloc;
            (void)d->Kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
            d->CmdCpu = NULL;
        }
        if (d->Kt->pfnEvictCb != NULL)
        {
            D3DDDICB_EVICT ev = {};
            ev.NumAllocations = 1;
            ev.AllocationList = &d->hCmdAlloc;
            (void)d->Kt->pfnEvictCb(d->hRtDevice.handle, &ev);
        }
        if (d->Kt->pfnDeallocate2Cb != NULL)
        {
            D3DDDICB_DEALLOCATE2 da = {};
            da.NumAllocations = 1;
            da.HandleList = &d->hCmdAlloc;
            (void)d->Kt->pfnDeallocate2Cb(d->hRtDevice.handle, &da);
        }
        d->hCmdAlloc = 0;
        d->CmdGpuVa = 0;
    }
    if (d->hRenderFence != 0 && d->Kt->pfnDestroySynchronizationObjectCb != NULL)
    {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT ds = { d->hRenderFence };
        (void)d->Kt->pfnDestroySynchronizationObjectCb(d->hRtDevice.handle, &ds);
        d->hRenderFence = 0;
    }
    if (d->hPagingQueue != 0)
    {
        D3DDDI_DESTROYPAGINGQUEUE q = {};
        q.hPagingQueue = d->hPagingQueue;
        (void)d->Kt->pfnDestroyPagingQueueCb(d->hRtDevice.handle, &q);
        d->hPagingQueue = 0;
    }
    if (d->hContext != NULL)
    {
        D3DDDICB_DESTROYCONTEXT c = {};
        c.hContext = d->hContext;
        (void)d->Kt->pfnDestroyContextCb(d->hRtDevice.handle, &c);
        d->hContext = NULL;
    }
}

static void EpiFillDevice20(D3DWDDM2_0DDI_DEVICEFUNCS* f)
{
    memcpy(f, c_Dev20Stubs, sizeof(c_Dev20Stubs));
    f->pfnCheckFormatSupport = EpiCheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels = EpiCheckMultisampleQualityLevels;
    f->pfnCheckCounterInfo = EpiCheckCounterInfo;
    f->pfnCheckDirectFlipSupport = EpiCheckDirectFlipSupport;
    f->pfnDestroyDevice = EpiDestroyDevice;
    f->pfnCalcPrivateResourceSize = EpiCalcPrivateResourceSize;
    f->pfnCreateResource = EpiCreateResource;
    f->pfnCalcPrivateOpenedResourceSize = EpiCalcPrivateOpenedResourceSize;
    f->pfnOpenResource = EpiOpenResource;
    f->pfnDestroyResource = EpiDestroyResource;
    f->pfnResourceMap = EpiResourceMap;
    f->pfnResourceUnmap = EpiResourceUnmap;
    f->pfnStagingResourceMap = EpiResourceMap;
    f->pfnStagingResourceUnmap = EpiResourceUnmap;
    f->pfnDynamicIABufferMapNoOverwrite = EpiResourceMap;
    f->pfnDynamicIABufferMapDiscard = EpiResourceMap;
    f->pfnDynamicConstantBufferMapDiscard = EpiResourceMap;
    f->pfnDynamicConstantBufferMapNoOverwrite = EpiResourceMap;
    f->pfnDynamicResourceMapDiscard = EpiResourceMap;
    f->pfnDynamicResourceUnmap = EpiResourceUnmap;
    f->pfnResourceCopy = EpiResourceCopy;
    f->pfnResourceConvert = EpiResourceCopy;
    f->pfnResourceCopyRegion = EpiResourceCopyRegion;
    f->pfnResourceConvertRegion = EpiResourceCopyRegion;
    f->pfnResourceUpdateSubresourceUP = EpiResourceUpdateSubresourceUP;
    f->pfnDefaultConstantBufferUpdateSubresourceUP = EpiResourceUpdateSubresourceUP;
    f->pfnCalcPrivateRenderTargetViewSize = EpiCalcPrivateRtvSize;
    f->pfnCreateRenderTargetView = EpiCreateRtv;
    f->pfnDestroyRenderTargetView = EpiDestroyRtv;
    f->pfnClearRenderTargetView = EpiClearRtv;
    f->pfnSetRenderTargets = EpiSetRenderTargets20;
    f->pfnSetViewports = EpiSetViewports20;
    f->pfnSetScissorRects = EpiSetScissorRects20;
    f->pfnIaSetTopology = EpiIaSetTopology20;
    f->pfnIaSetVertexBuffers = EpiIaSetVertexBuffers20;
    f->pfnDraw = EpiDraw20;
    f->pfnFlush = EpiFlush20;
}

static void EpiFillDxgi14(DXGI1_4_DDI_BASE_FUNCTIONS* f)
{
    memcpy(f, c_Dxgi14Stubs, sizeof(c_Dxgi14Stubs));
    f->pfnPresent = EpiDxgiPresent;
    f->pfnPresent1 = EpiDxgiPresent1;
    f->pfnRotateResourceIdentities = EpiDxgiRotate;
    f->pfnSetDisplayMode = EpiDxgiSetDisplayMode;
}
