// Epinephrine UMD, software 3D backend (umd.cfg Versions=4, the default): a complete D3D11 device drawn by the
// system's software rasterizer, d3d10warp.dll, behind Epinephrine's own adapter.
// SPDX-License-Identifier: MIT
// Included by epiumd.cpp after epiumd_dev20.inc.
//
// Why: DWM does not fall back to WARP on a full WDDM display adapter. When D3D11CreateDevice fails on the adapter that
// owns the output, dwmcore.dll retries for a few frames and then ends the process with 0x8898008D
// (MILERR_NO_HARDWARE_DEVICE); winlogon starts it again and the panel stays black. A device whose Draw does nothing
// keeps DWM alive but flips black primaries. DWM needs a device on this adapter that really draws.
//
// How: d3d10warp.dll is itself a user-mode display driver (OpenAdapter10_2). It is opened here with callbacks that go
// to a device on its own kernel driver, the Basic Render adapter, through the documented D3DKMT thunks, so its command
// submission and fences work as usual. Only the allocations that carry a runtime resource handle (shared surfaces, swap
// chain buffers, primaries) are created on Epinephrine's adapter: WARP draws straight into their CPU mapping and the
// KMD flips, blits and scans them out. The D3D DDI table is WARP's own; the few entries that touch those allocations
// are replaced.

#include "../epi_surface.hxx"

#define EPI_WARP_RES_MAGIC   0x52575045u   // 'EPWR'
#define EPI_UMD_ALLOC_CACHED 0x20          // EPI_ALLOC_CACHED: cached system memory behind the aperture segment
#define EPI_UMD_INFO_MAGIC   0x4D555045u   // 'EPUM'

// Allocation private data of d3d10warp.dll, the part used here (same layout in 22621 and 29683).
struct EPI_WARP_BLOB
{
    UINT Dim;                       // D3D10DDIRESOURCE_TYPE
    UINT Width, Height, Depth;
    UINT Format;                    // DXGI_FORMAT
    UINT Pitch;                     // bytes; written by WARP, ignored when it opens a surface (epi_surface.hxx)
    UINT Bytes;                     // all mips and array slices
    UINT ArraySize, MipLevels, Usage, BindFlags, Samples;
    UINT Rest[12];
};
static_assert(sizeof(EPI_WARP_BLOB) == 96, "WARP allocation private data");

// Resource private data of an Epinephrine allocation made for WARP; OpenResource reads it back in the other process.
struct EPI_WARP_RES_DESC
{
    ULONG Magic;
    ULONG Bytes;
    EPI_WARP_BLOB Blob;
};

struct EPI_WARP_ALLOC
{
    EPI_WARP_ALLOC* Next;
    D3DKMT_HANDLE hAlloc;           // on Epinephrine's adapter
    HANDLE hRt;                     // runtime resource that owns the kernel allocation
    void* hDrv;                     // driver resource that uses it now (RotateResourceIdentities moves it)
    ULONG Bytes;
    BOOL Primary, Opened, Cleared;
};

struct EPI_WARP_FENCE
{
    D3DKMT_HANDLE hFence;
    UINT64 LastValue;
    UINT64 WaitedValue;
};
static const UINT EPI_WARP_MAX_FENCES = 16;

struct EPI_WARP_DEVICE
{
    EPI_WARP_DEVICE* Next;
    void* Key;                      // hDrvDevice.pDrvPrivate: WARP's device, as the runtime passes it to every DDI
    EPI_UMD_DEVICE D;               // the device on Epinephrine's adapter: runtime callbacks, context, paging queue
    BOOL OwnKmd;                    // the outer adapter is Epinephrine (FALSE only in the host test)
    D3DKMT_HANDLE hKmt;             // D3DKMT device on the Basic Render adapter
    D3DDDI_DEVICECALLBACKS Kt;      // what WARP calls
    D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS Um;
    DXGI_DDI_BASE_CALLBACKS Dx;
    D3DWDDM2_0DDI_DEVICEFUNCS F;    // what WARP implements
    DXGI1_4_DDI_BASE_FUNCTIONS X;
    SRWLOCK Lock;                   // Allocs, Fences
    EPI_WARP_ALLOC* Allocs;
    EPI_WARP_FENCE Fences[EPI_WARP_MAX_FENCES];
    volatile LONG OuterAllocs, OuterTotal, Presents, Flushes, Waits, WaitFails, Submits;
    // Optional DDI profiler (umd.cfg ProfileDdi=1): zero overhead when off.
    volatile LONG ProfDraw, ProfDrawIdx, ProfDrawInst, ProfDrawIdxInst, ProfDispatch;
    volatile LONG ProfClearRtv, ProfClearDsv, ProfClearView, ProfCopy, ProfCopyReg, ProfUpdateSub, ProfResolve;
    volatile LONG ProfVs, ProfPs, ProfGs, ProfHs, ProfDs, ProfCs;
    volatile LONG ProfBlend, ProfDss, ProfRast, ProfSampler, ProfLayout, ProfMapRes, ProfMapDyn, ProfMapStg;
    volatile LONG ProfFmtBits[4];   // bit i => DXGI_FORMAT i (0..127) created/opened
};

// The resource being created on this thread: WARP calls pfnAllocateCb from inside pfnCreateResource.
struct EPI_WARP_CREATE
{
    const D3D11DDIARG_CREATERESOURCE* Args;
    void* hDrv;
};
static __declspec(thread) EPI_WARP_CREATE* t_WarpCreate;

static SRWLOCK g_WarpDevicesLock = SRWLOCK_INIT;
static EPI_WARP_DEVICE* g_WarpDevices;

static HRESULT EpiNt(NTSTATUS st)
{
    if (st == (NTSTATUS)0x00000103) { return E_PENDING; }                                    // STATUS_PENDING
    if (st >= 0) { return S_OK; }
    if (st == (NTSTATUS)0xC0000017 || st == (NTSTATUS)0xC000009A || st == (NTSTATUS)0xC01E0100) { return E_OUTOFMEMORY; }
    if (st == (NTSTATUS)0xC00002B6) { return D3DDDIERR_DEVICEREMOVED; }                      // STATUS_DEVICE_REMOVED
    return HRESULT_FROM_NT(st);
}

static EPI_WARP_DEVICE* EpiWarpByKey(void* Key)
{
    AcquireSRWLockShared(&g_WarpDevicesLock);
    EPI_WARP_DEVICE* w = g_WarpDevices;
    while (w != NULL && w->Key != Key) { w = w->Next; }
    ReleaseSRWLockShared(&g_WarpDevicesLock);
    return w;
}
static EPI_WARP_DEVICE* EpiWarpByCoreLayer(D3D10DDI_HRTCORELAYER h)
{
    AcquireSRWLockShared(&g_WarpDevicesLock);
    EPI_WARP_DEVICE* w = g_WarpDevices;
    while (w != NULL && w->D.hRtCoreLayer.handle != h.handle) { w = w->Next; }
    ReleaseSRWLockShared(&g_WarpDevicesLock);
    return w;
}
static EPI_WARP_DEVICE* EpiWarpDev(HANDLE hRtDevice) { return static_cast<EPI_WARP_DEVICE*>(hRtDevice); }

static BOOL EpiWarpIsOuter(EPI_WARP_DEVICE* w, D3DKMT_HANDLE h, EPI_WARP_ALLOC* Out)
{
    BOOL found = FALSE;
    AcquireSRWLockShared(&w->Lock);
    for (const EPI_WARP_ALLOC* a = w->Allocs; a != NULL; a = a->Next)
    {
        if (a->hAlloc == h) { if (Out != NULL) { *Out = *a; } found = TRUE; break; }
    }
    ReleaseSRWLockShared(&w->Lock);
    return found;
}
static D3DKMT_HANDLE EpiWarpAllocOf(EPI_WARP_DEVICE* w, DXGI_DDI_HRESOURCE hRes)
{
    D3DKMT_HANDLE h = 0;
    AcquireSRWLockShared(&w->Lock);
    for (const EPI_WARP_ALLOC* a = w->Allocs; a != NULL; a = a->Next)
    {
        if (a->hDrv == reinterpret_cast<void*>(hRes)) { h = a->hAlloc; break; }
    }
    ReleaseSRWLockShared(&w->Lock);
    return h;
}
static BOOL EpiWarpTrack(EPI_WARP_DEVICE* w, const EPI_WARP_ALLOC* Src)
{
    EPI_WARP_ALLOC* a = static_cast<EPI_WARP_ALLOC*>(HeapAlloc(GetProcessHeap(), 0, sizeof(*a)));
    if (a == NULL) { return FALSE; }
    *a = *Src;
    AcquireSRWLockExclusive(&w->Lock);
    a->Next = w->Allocs;
    w->Allocs = a;
    ReleaseSRWLockExclusive(&w->Lock);
    InterlockedIncrement(&w->OuterAllocs);
    InterlockedIncrement(&w->OuterTotal);
    return TRUE;
}
static BOOL EpiWarpForget(EPI_WARP_DEVICE* w, HANDLE hRt)
{
    BOOL found = FALSE;
    AcquireSRWLockExclusive(&w->Lock);
    for (EPI_WARP_ALLOC** pp = &w->Allocs; *pp != NULL;)
    {
        EPI_WARP_ALLOC* a = *pp;
        if (a->hRt != hRt) { pp = &a->Next; continue; }
        *pp = a->Next;
        HeapFree(GetProcessHeap(), 0, a);
        InterlockedDecrement(&w->OuterAllocs);
        found = TRUE;
    }
    ReleaseSRWLockExclusive(&w->Lock);
    return found;
}

// Waits on the CPU until everything WARP has submitted is drawn. Epinephrine's contexts know nothing about WARP's
// fences, so this runs before a surface is handed to the kernel (present), to another process (flush), or unmapped /
// freed on Epinephrine (unlock / deallocate, otherwise WARP's async threads race with page unmap and corrupt memory).
static void EpiWarpWait(EPI_WARP_DEVICE* w)
{
    D3DKMT_HANDLE fences[EPI_WARP_MAX_FENCES];
    UINT64 values[EPI_WARP_MAX_FENCES];
    UINT count = 0;
    AcquireSRWLockShared(&w->Lock);
    for (UINT i = 0; i < EPI_WARP_MAX_FENCES; ++i)
    {
        if (w->Fences[i].hFence != 0 && w->Fences[i].WaitedValue < w->Fences[i].LastValue)
        {
            fences[count] = w->Fences[i].hFence;
            values[count] = w->Fences[i].LastValue;
            ++count;
        }
    }
    ReleaseSRWLockShared(&w->Lock);
    if (count == 0) { return; }
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU a = {};
    a.hDevice = w->hKmt;
    a.ObjectCount = count;
    a.ObjectHandleArray = fences;
    a.FenceValueArray = values;
    const NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&a);
    InterlockedIncrement(&w->Waits);
    if (st < 0)
    {
        if (InterlockedIncrement(&w->WaitFails) <= 4) { EpiLog("warp wait %u fences (val0=%llu) -> 0x%08X", count, values[0], (UINT)st); }
        return;
    }
    AcquireSRWLockExclusive(&w->Lock);
    for (UINT j = 0; j < count; ++j)
    {
        for (UINT i = 0; i < EPI_WARP_MAX_FENCES; ++i)
        {
            if (w->Fences[i].hFence == fences[j] && w->Fences[i].WaitedValue < values[j])
            {
                w->Fences[i].WaitedValue = values[j];
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&w->Lock);
}

// ---- kernel callbacks WARP gets: Basic Render through D3DKMT, runtime resources on Epinephrine ----

// Slots WARP is not expected to use: named by index in the log, answered with E_NOTIMPL.
static HRESULT EpiWarpNoCb(int Slot)
{
    static volatile LONG s_Logged;
    if (InterlockedIncrement(&s_Logged) <= 16) { EpiLog("warp callback slot %d is not implemented", Slot); }
    return E_NOTIMPL;
}
template <int I> static HRESULT APIENTRY EpiWarpNoCbT() { return EpiWarpNoCb(I); }
template <int I> struct EPI_WARP_FILL
{
    static void Do(void** t) { t[I] = reinterpret_cast<void*>(&EpiWarpNoCbT<I>); EPI_WARP_FILL<I - 1>::Do(t); }
};
template <> struct EPI_WARP_FILL<-1> { static void Do(void**) {} };

static HRESULT EpiWarpAllocateOuter(EPI_WARP_DEVICE* w, D3DDDICB_ALLOCATE* p)
{
    D3DDDI_ALLOCATIONINFO2* in = p->pAllocationInfo2;
    if (p->NumAllocations != 1 || in == NULL || in->pPrivateDriverData == NULL ||
        in->PrivateDriverDataSize != sizeof(EPI_WARP_BLOB))
    {
        EpiLog("warp allocate: %u allocations, private data %u bytes -> E_INVALIDARG", p->NumAllocations,
               in != NULL ? in->PrivateDriverDataSize : 0);
        return E_INVALIDARG;
    }
    EPI_WARP_RES_DESC rd = { EPI_WARP_RES_MAGIC, sizeof(rd), *static_cast<const EPI_WARP_BLOB*>(in->pPrivateDriverData) };
    const EPI_WARP_BLOB& b = rd.Blob;
    const EPI_WARP_CREATE* cr = t_WarpCreate;
    const DXGI_DDI_PRIMARY_DESC* prim = (cr != NULL) ? cr->Args->pPrimaryDesc : NULL;
    if (b.Bytes == 0 || b.Pitch == 0 || b.Width == 0 || (b.Dim != D3D10DDIRESOURCE_BUFFER && b.Bytes < b.Pitch) ||
        (cr != NULL && b.Width != cr->Args->pMipInfoList[0].TexelWidth))
    {
        // Another WARP build with another layout: refuse instead of scanning out garbage.
        EpiLog("warp allocate: unknown private data %u %ux%u pitch %u bytes %u -> E_FAIL", b.Dim, b.Width, b.Height, b.Pitch, b.Bytes);
        return E_FAIL;
    }
    EPI_UMD_ALLOC_DESC a = {};
    a.Magic = EPI_UMD_ALLOC_MAGIC;
    // dxgkrnl refuses Cached for primaries (v155 ETW AzureTriage "Cached ... and Primary flags can't be specified").
    a.Flags = EPI_UMD_ALLOC_CPUVIS | (prim != NULL ? EPI_UMD_ALLOC_PRIMARY : EPI_UMD_ALLOC_CACHED) |
              ((cr != NULL && (cr->Args->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)) ? EPI_UMD_ALLOC_SHARED : 0);
    a.Width = (b.Dim == D3D10DDIRESOURCE_BUFFER) ? (b.Width + 3) / 4 : b.Width;
    a.Height = b.Height ? b.Height : 1;
    a.Pitch = b.Pitch;
    a.Format = EpiDdiFormat((DXGI_FORMAT)b.Format);
    a.SourceId = (prim != NULL) ? prim->VidPnSourceId : 0;
    if (prim != NULL)
    {
        a.RefreshRate.Numerator = prim->ModeDesc.RefreshRate.Numerator;
        a.RefreshRate.Denominator = prim->ModeDesc.RefreshRate.Denominator;
    }
    a.SizeBytes = (b.Bytes + 0xFFFu) & ~0xFFFu;

    D3DDDI_ALLOCATIONINFO2 ai = {};
    ai.pPrivateDriverData = w->OwnKmd ? static_cast<void*>(&a) : in->pPrivateDriverData;
    ai.PrivateDriverDataSize = w->OwnKmd ? (UINT)sizeof(a) : in->PrivateDriverDataSize;
    ai.VidPnSourceId = a.SourceId;
    ai.Flags.Primary = (prim != NULL) ? 1 : 0;
    D3DDDICB_ALLOCATE al = {};
    al.pPrivateDriverData = w->OwnKmd ? &rd : NULL;
    al.PrivateDriverDataSize = w->OwnKmd ? (UINT)sizeof(rd) : 0;
    al.hResource = p->hResource;
    al.NumAllocations = 1;
    al.pAllocationInfo2 = &ai;
    const HRESULT hr = w->D.Kt->pfnAllocateCb(w->D.hRtDevice.handle, &al);
    HRESULT hrRes = S_FALSE;
    if (SUCCEEDED(hr))
    {
        p->hKMResource = al.hKMResource;
        in->hAllocation = ai.hAllocation;
        in->GpuVirtualAddress = ai.GpuVirtualAddress;
        hrRes = EpiMakeResident(&w->D, ai.hAllocation);
        const EPI_WARP_ALLOC t = { NULL, ai.hAllocation, p->hResource, (cr != NULL) ? cr->hDrv : NULL, a.SizeBytes,
                                   (prim != NULL) ? TRUE : FALSE, FALSE, FALSE };
        if (!EpiWarpTrack(w, &t)) { return E_OUTOFMEMORY; }   // the runtime frees the allocation with the resource
    }
    const LONG n = w->OuterTotal;
    if (n <= 16 || FAILED(hr) || FAILED(hrRes))
    {
        EpiLog("warp allocate #%ld %ux%u fmt %u pitch %u bytes 0x%X flags 0x%X misc 0x%X -> 0x%08X hAlloc 0x%X resident 0x%08X", n,
               b.Width, b.Height, b.Format, b.Pitch, b.Bytes, a.Flags, cr != NULL ? cr->Args->MiscFlags : 0, (UINT)hr,
               ai.hAllocation, (UINT)hrRes);
    }
    return hr;
}

static HRESULT APIENTRY EpiWarpAllocateCb(HANDLE hDevice, D3DDDICB_ALLOCATE* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    if (p->hResource != NULL) { return EpiWarpAllocateOuter(w, p); }
    D3DKMT_CREATEALLOCATION a = {};
    a.hDevice = w->hKmt;
    a.pPrivateDriverData = p->pPrivateDriverData;
    a.PrivateDriverDataSize = p->PrivateDriverDataSize;
    a.NumAllocations = p->NumAllocations;
    a.pAllocationInfo2 = p->pAllocationInfo2;
    const HRESULT hr = EpiNt(D3DKMTCreateAllocation2(&a));
    p->hKMResource = a.hResource;
    if (FAILED(hr))
    {
        static volatile LONG s_Logged;
        if (InterlockedIncrement(&s_Logged) <= 8)
        {
            const D3DDDI_ALLOCATIONINFO2* ai = p->pAllocationInfo2;
            const EPI_WARP_BLOB* b = (ai != NULL && ai->PrivateDriverDataSize == sizeof(EPI_WARP_BLOB))
                                         ? static_cast<const EPI_WARP_BLOB*>(ai->pPrivateDriverData) : NULL;
            EpiLog("warp D3DKMTCreateAllocation2 -> 0x%08X (%u allocations, resource data %u, data %u, flags 0x%X, sysmem %p, "
                   "dim %u %ux%ux%u fmt %u pitch %u bytes 0x%X array %u mips %u)", (UINT)hr, p->NumAllocations,
                   p->PrivateDriverDataSize, ai != NULL ? ai->PrivateDriverDataSize : 0, ai != NULL ? ai->Flags.Value : 0,
                   ai != NULL ? ai->pSystemMem : NULL, b != NULL ? b->Dim : 0, b != NULL ? b->Width : 0,
                   b != NULL ? b->Height : 0, b != NULL ? b->Depth : 0, b != NULL ? b->Format : 0, b != NULL ? b->Pitch : 0,
                   b != NULL ? b->Bytes : 0, b != NULL ? b->ArraySize : 0, b != NULL ? b->MipLevels : 0);
        }
    }
    return hr;
}

// Splits a handle list between the two adapters: calls Outer for each of Epinephrine's allocations and returns the
// handles of the Basic Render device in Inner (the caller's array when there is nothing to split).
template <typename FN> static UINT EpiWarpSplit(EPI_WARP_DEVICE* w, const D3DKMT_HANDLE* List, UINT Count,
                                                D3DKMT_HANDLE* Inner, UINT Capacity, FN Outer)
{
    UINT n = 0;
    for (UINT i = 0; i < Count; ++i)
    {
        if (EpiWarpIsOuter(w, List[i], NULL)) { Outer(List[i]); }
        else if (n < Capacity) { Inner[n++] = List[i]; }
    }
    return n;
}

static HRESULT EpiWarpDeallocate(EPI_WARP_DEVICE* w, HANDLE hResource, UINT Count, const D3DKMT_HANDLE* List,
                                 D3DDDICB_DESTROYALLOCATION2FLAGS Flags)
{
    if (hResource != NULL)
    {
        // Drain WARP's async Basic Render threads before Epinephrine unmaps/frees the surface.
        EpiWarpWait(w);
        (void)EpiWarpForget(w, hResource);
        D3DDDICB_DEALLOCATE2 d = {};
        d.hResource = hResource;
        d.Flags = Flags;
        return w->D.Kt->pfnDeallocate2Cb(w->D.hRtDevice.handle, &d);
    }
    // Check if any bare handle belongs to Epinephrine before forwarding to Basic Render.
    BOOL hasOuter = FALSE;
    for (UINT i = 0; List != NULL && i < Count; ++i)
    {
        if (EpiWarpIsOuter(w, List[i], NULL)) { hasOuter = TRUE; break; }
    }
    if (hasOuter)
    {
        EpiWarpWait(w);
        for (UINT i = 0; i < Count;)
        {
            D3DKMT_HANDLE inner[64], outer[64];
            UINT nIn = 0, nOut = 0;
            const UINT chunk = min(Count - i, (UINT)ARRAYSIZE(inner));
            for (UINT j = 0; j < chunk; ++j)
            {
                if (EpiWarpIsOuter(w, List[i + j], NULL)) { outer[nOut++] = List[i + j]; }
                else { inner[nIn++] = List[i + j]; }
            }
            if (nOut != 0)
            {
                AcquireSRWLockExclusive(&w->Lock);
                for (UINT k = 0; k < nOut; ++k)
                {
                    for (EPI_WARP_ALLOC** pp = &w->Allocs; *pp != NULL;)
                    {
                        EPI_WARP_ALLOC* al = *pp;
                        if (al->hAlloc != outer[k]) { pp = &al->Next; continue; }
                        *pp = al->Next;
                        HeapFree(GetProcessHeap(), 0, al);
                        InterlockedDecrement(&w->OuterAllocs);
                    }
                }
                ReleaseSRWLockExclusive(&w->Lock);
                D3DDDICB_DEALLOCATE2 d = {};
                d.HandleList = outer;
                d.NumAllocations = nOut;
                d.Flags = Flags;
                (void)w->D.Kt->pfnDeallocate2Cb(w->D.hRtDevice.handle, &d);
            }
            if (nIn != 0)
            {
                D3DKMT_DESTROYALLOCATION2 a = {};
                a.hDevice = w->hKmt;
                a.phAllocationList = inner;
                a.AllocationCount = nIn;
                a.Flags = Flags;
                const HRESULT hr = EpiNt(D3DKMTDestroyAllocation2(&a));
                if (FAILED(hr)) { return hr; }
            }
            i += chunk;
        }
        return S_OK;
    }
    D3DKMT_DESTROYALLOCATION2 a = {};
    a.hDevice = w->hKmt;
    a.phAllocationList = List;
    a.AllocationCount = Count;
    a.Flags = Flags;
    return EpiNt(D3DKMTDestroyAllocation2(&a));
}
static HRESULT APIENTRY EpiWarpDeallocate2Cb(HANDLE hDevice, const D3DDDICB_DEALLOCATE2* p)
{
    return EpiWarpDeallocate(EpiWarpDev(hDevice), p->hResource, p->NumAllocations, p->HandleList, p->Flags);
}
static HRESULT APIENTRY EpiWarpDeallocateCb(HANDLE hDevice, const D3DDDICB_DEALLOCATE* p)
{
    const D3DDDICB_DESTROYALLOCATION2FLAGS none = {};
    return EpiWarpDeallocate(EpiWarpDev(hDevice), p->hResource, p->NumAllocations, p->HandleList, none);
}

static HRESULT APIENTRY EpiWarpLockCb(HANDLE hDevice, D3DDDICB_LOCK* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    EPI_WARP_ALLOC o;
    if (EpiWarpIsOuter(w, p->hAllocation, &o))
    {
        D3DDDICB_LOCK2 lk = {};
        lk.hAllocation = p->hAllocation;
        const HRESULT hr = w->D.Kt->pfnLock2Cb(w->D.hRtDevice.handle, &lk);
        if (FAILED(hr)) { EpiLog("warp lock hAlloc 0x%X -> 0x%08X", p->hAllocation, (UINT)hr); return hr; }
        if (!o.Opened && !o.Cleared && lk.pData != NULL)
        {
            // New aperture pages keep the contents of their last owner.
            memset(lk.pData, 0, o.Bytes);
            AcquireSRWLockExclusive(&w->Lock);
            for (EPI_WARP_ALLOC* a = w->Allocs; a != NULL; a = a->Next) { if (a->hAlloc == p->hAllocation) { a->Cleared = TRUE; } }
            ReleaseSRWLockExclusive(&w->Lock);
        }
        p->pData = lk.pData;
        p->GpuVirtualAddress = 0;
        return hr;
    }
    D3DKMT_LOCK a = {};
    a.hDevice = w->hKmt;
    a.hAllocation = p->hAllocation;
    a.PrivateDriverData = p->PrivateDriverData;
    a.NumPages = p->NumPages;
    a.pPages = p->pPages;
    a.Flags = p->Flags;
    const HRESULT hr = EpiNt(D3DKMTLock(&a));
    p->hAllocation = a.hAllocation;
    p->pData = a.pData;
    p->GpuVirtualAddress = a.GpuVirtualAddress;
    return hr;
}
static HRESULT APIENTRY EpiWarpLock2Cb(HANDLE hDevice, D3DDDICB_LOCK2* p)
{
    D3DDDICB_LOCK l = {};
    l.hAllocation = p->hAllocation;
    if (EpiWarpIsOuter(EpiWarpDev(hDevice), p->hAllocation, NULL))
    {
        const HRESULT hr = EpiWarpLockCb(hDevice, &l);
        p->pData = l.pData;
        return hr;
    }
    D3DKMT_LOCK2 a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.hAllocation = p->hAllocation;
    a.Flags = p->Flags;
    const HRESULT hr = EpiNt(D3DKMTLock2(&a));
    p->pData = a.pData;
    return hr;
}

static HRESULT APIENTRY EpiWarpUnlockCb(HANDLE hDevice, const D3DDDICB_UNLOCK* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    BOOL drained = FALSE;
    for (UINT i = 0; i < p->NumAllocations;)
    {
        D3DKMT_HANDLE inner[64];
        const UINT count = min(p->NumAllocations - i, (UINT)ARRAYSIZE(inner));
        const UINT n = EpiWarpSplit(w, p->phAllocations + i, count, inner, ARRAYSIZE(inner), [w, &drained](D3DKMT_HANDLE h) {
            if (!drained) { EpiWarpWait(w); drained = TRUE; }
            D3DDDICB_UNLOCK2 u = {};
            u.hAllocation = h;
            (void)w->D.Kt->pfnUnlock2Cb(w->D.hRtDevice.handle, &u);
        });
        if (n != 0)
        {
            D3DKMT_UNLOCK a = {};
            a.hDevice = w->hKmt;
            a.NumAllocations = n;
            a.phAllocations = inner;
            const HRESULT hr = EpiNt(D3DKMTUnlock(&a));
            if (FAILED(hr)) { return hr; }
        }
        i += count;
    }
    return S_OK;
}
static HRESULT APIENTRY EpiWarpUnlock2Cb(HANDLE hDevice, const D3DDDICB_UNLOCK2* p)
{
    if (EpiWarpIsOuter(EpiWarpDev(hDevice), p->hAllocation, NULL))
    {
        const D3DDDICB_UNLOCK u = { 1, &p->hAllocation };
        return EpiWarpUnlockCb(hDevice, &u);
    }
    D3DKMT_UNLOCK2 a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.hAllocation = p->hAllocation;
    return EpiNt(D3DKMTUnlock2(&a));
}

static HRESULT APIENTRY EpiWarpEscapeCb(HANDLE hAdapter, const D3DDDICB_ESCAPE* p)
{
    // The first argument is the runtime's adapter handle here; the device handle, when given, is in the structure.
    const EPI_UMD_ADAPTER* ad = (p->hDevice != NULL) ? EpiWarpDev(p->hDevice)->D.Adapter : static_cast<EPI_UMD_ADAPTER*>(hAdapter);
    D3DKMT_ESCAPE a = {};
    a.hAdapter = ad->WarpKmt;
    a.hDevice = (p->hDevice != NULL) ? EpiWarpDev(p->hDevice)->hKmt : 0;
    a.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    a.Flags = p->Flags;
    a.pPrivateDriverData = p->pPrivateDriverData;
    a.PrivateDriverDataSize = p->PrivateDriverDataSize;
    a.hContext = HandleToULong(p->hContext);
    return EpiNt(D3DKMTEscape(&a));
}

static HRESULT APIENTRY EpiWarpCreatePagingQueueCb(HANDLE hDevice, D3DDDICB_CREATEPAGINGQUEUE* p)
{
    D3DKMT_CREATEPAGINGQUEUE a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.Priority = p->Priority;
    a.PhysicalAdapterIndex = p->PhysicalAdapterIndex;
    const HRESULT hr = EpiNt(D3DKMTCreatePagingQueue(&a));
    p->hPagingQueue = a.hPagingQueue;
    p->hSyncObject = a.hSyncObject;
    p->FenceValueCPUVirtualAddress = a.FenceValueCPUVirtualAddress;
    return hr;
}
static HRESULT APIENTRY EpiWarpDestroyPagingQueueCb(HANDLE, const D3DDDI_DESTROYPAGINGQUEUE* p)
{
    D3DDDI_DESTROYPAGINGQUEUE a = *p;
    return EpiNt(D3DKMTDestroyPagingQueue(&a));
}

static HRESULT EpiWarpCreateContextKmt(EPI_WARP_DEVICE* w, UINT Node, UINT Affinity, D3DDDI_CREATECONTEXTFLAGS Flags,
                                       void* Priv, UINT PrivSize, HANDLE* Out)
{
    D3DKMT_CREATECONTEXTVIRTUAL a = {};
    a.hDevice = w->hKmt;
    a.NodeOrdinal = Node;
    a.EngineAffinity = Affinity;
    a.Flags = Flags;
    a.pPrivateDriverData = Priv;
    a.PrivateDriverDataSize = PrivSize;
    a.ClientHint = D3DKMT_CLIENTHINT_DX11;
    const HRESULT hr = EpiNt(D3DKMTCreateContextVirtual(&a));
    *Out = SUCCEEDED(hr) ? ULongToHandle(a.hContext) : NULL;
    if (FAILED(hr)) { EpiLog("warp D3DKMTCreateContextVirtual node %u -> 0x%08X", Node, (UINT)hr); }
    return hr;
}
static HRESULT APIENTRY EpiWarpCreateContextVirtualUm(D3D10DDI_HRTCORELAYER hCore, D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL* p)
{
    EPI_WARP_DEVICE* w = EpiWarpByCoreLayer(hCore);
    if (w == NULL) { return E_INVALIDARG; }
    return EpiWarpCreateContextKmt(w, p->NodeOrdinal, p->EngineAffinity, p->Flags, p->pPrivateDriverData,
                                   p->PrivateDriverDataSize, &p->hContext);
}
static HRESULT APIENTRY EpiWarpCreateContextUm(D3D10DDI_HRTCORELAYER, D3DWDDM2_0DDICB_CREATECONTEXT* p)
{
    EpiLog("warp asked for a legacy context (node %u) -> E_NOTIMPL", p->NodeOrdinal);
    return E_NOTIMPL;
}
static HRESULT APIENTRY EpiWarpCreateContextVirtualCb(HANDLE hDevice, D3DDDICB_CREATECONTEXTVIRTUAL* p)
{
    return EpiWarpCreateContextKmt(EpiWarpDev(hDevice), p->NodeOrdinal, p->EngineAffinity, p->Flags, p->pPrivateDriverData,
                                   p->PrivateDriverDataSize, &p->hContext);
}
static HRESULT APIENTRY EpiWarpDestroyContextCb(HANDLE, const D3DDDICB_DESTROYCONTEXT* p)
{
    D3DKMT_DESTROYCONTEXT a = { HandleToULong(p->hContext) };
    return EpiNt(D3DKMTDestroyContext(&a));
}

static HRESULT APIENTRY EpiWarpCreateSync2Cb(HANDLE hDevice, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* p)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.Info = p->Info;
    const HRESULT hr = EpiNt(D3DKMTCreateSynchronizationObject2(&a));
    p->Info = a.Info;
    p->hSyncObject = a.hSyncObject;
    return hr;
}
static HRESULT APIENTRY EpiWarpDestroySyncCb(HANDLE hDevice, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    if (w != NULL && p != NULL && p->hSyncObject != 0)
    {
        AcquireSRWLockExclusive(&w->Lock);
        for (UINT i = 0; i < EPI_WARP_MAX_FENCES; ++i)
        {
            if (w->Fences[i].hFence == p->hSyncObject)
            {
                w->Fences[i].hFence = 0;
                w->Fences[i].LastValue = 0;
                w->Fences[i].WaitedValue = 0;
                break;
            }
        }
        ReleaseSRWLockExclusive(&w->Lock);
    }
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT a = { p->hSyncObject };
    return EpiNt(D3DKMTDestroySynchronizationObject(&a));
}

static HRESULT APIENTRY EpiWarpSubmitCommandCb(HANDLE hDevice, const D3DDDICB_SUBMITCOMMAND* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    if (p->BroadcastContextCount == 0 || p->BroadcastContextCount > D3DDDI_MAX_BROADCAST_CONTEXT) { return E_INVALIDARG; }
    D3DKMT_SUBMITCOMMAND a = {};
    a.Commands = p->Commands;
    a.CommandLength = p->CommandLength;
    a.Flags.NullRendering = p->Flags.NullRendering;
    a.BroadcastContextCount = p->BroadcastContextCount;
    for (UINT i = 0; i < p->BroadcastContextCount; ++i) { a.BroadcastContext[i] = HandleToULong(p->BroadcastContext[i]); }
    a.pPrivateDriverData = p->pPrivateDriverData;
    a.PrivateDriverDataSize = p->PrivateDriverDataSize;
    a.NumHistoryBuffers = p->NumHistoryBuffers;
    a.HistoryBufferArray = p->HistoryBufferArray;
    // Primaries belong to Epinephrine's adapter: unknown to the Basic Render context, never written by its engine.
    InterlockedIncrement(&w->Submits);
    return EpiNt(D3DKMTSubmitCommand(&a));
}

static void EpiWarpNoteFence(EPI_WARP_DEVICE* w, UINT Count, const D3DKMT_HANDLE* Objects, const UINT64* Values)
{
    if (Count == 0 || Objects == NULL || Values == NULL) { return; }
    AcquireSRWLockExclusive(&w->Lock);
    for (UINT j = 0; j < Count; ++j)
    {
        if (Objects[j] == 0) { continue; }
        UINT slot = EPI_WARP_MAX_FENCES;
        UINT empty = EPI_WARP_MAX_FENCES;
        for (UINT i = 0; i < EPI_WARP_MAX_FENCES; ++i)
        {
            if (w->Fences[i].hFence == Objects[j]) { slot = i; break; }
            // A fence that was waited for up to its last value has nothing left to lose.
            if (empty == EPI_WARP_MAX_FENCES && w->Fences[i].WaitedValue >= w->Fences[i].LastValue) { empty = i; }
        }
        if (slot == EPI_WARP_MAX_FENCES)
        {
            slot = (empty != EPI_WARP_MAX_FENCES) ? empty : (EPI_WARP_MAX_FENCES - 1);
            w->Fences[slot].hFence = Objects[j];
            w->Fences[slot].LastValue = 0;
            w->Fences[slot].WaitedValue = 0;
        }
        if (Values[j] > w->Fences[slot].LastValue) { w->Fences[slot].LastValue = Values[j]; }
    }
    ReleaseSRWLockExclusive(&w->Lock);
}
static HRESULT APIENTRY EpiWarpSignalFromGpu2Cb(HANDLE hDevice, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2* p)
{
    if (p->BroadcastContextCount > D3DDDI_MAX_BROADCAST_CONTEXT) { return E_INVALIDARG; }
    D3DKMT_HANDLE ctx[D3DDDI_MAX_BROADCAST_CONTEXT];
    for (UINT i = 0; i < p->BroadcastContextCount; ++i) { ctx[i] = HandleToULong(p->BroadcastContextArray[i]); }
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 a = {};
    a.ObjectCount = p->ObjectCount;
    a.ObjectHandleArray = p->ObjectHandleArray;
    a.Flags = p->Flags;
    a.BroadcastContextCount = p->BroadcastContextCount;
    a.BroadcastContextArray = ctx;
    static_assert(sizeof(a.Reserved) == sizeof(p->Reserved), "fence union");
    memcpy(a.Reserved, p->Reserved, sizeof(a.Reserved));
    const HRESULT hr = EpiNt(D3DKMTSignalSynchronizationObjectFromGpu2(&a));
    if (SUCCEEDED(hr) && !p->Flags.EnqueueCpuEvent)
    {
        EpiWarpNoteFence(EpiWarpDev(hDevice), p->ObjectCount, p->ObjectHandleArray, p->MonitoredFenceValueArray);
    }
    return hr;
}
static HRESULT APIENTRY EpiWarpSignalFromGpuCb(HANDLE hDevice, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU* p)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU a = {};
    a.hContext = HandleToULong(p->hContext);
    a.ObjectCount = p->ObjectCount;
    a.ObjectHandleArray = p->ObjectHandleArray;
    memcpy(a.Reserved, p->Reserved, sizeof(a.Reserved));
    const HRESULT hr = EpiNt(D3DKMTSignalSynchronizationObjectFromGpu(&a));
    if (SUCCEEDED(hr))
    {
        EpiWarpNoteFence(EpiWarpDev(hDevice), p->ObjectCount, p->ObjectHandleArray, p->MonitoredFenceValueArray);
    }
    return hr;
}
static HRESULT APIENTRY EpiWarpWaitFromGpuCb(HANDLE, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU* p)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU a = {};
    a.hContext = HandleToULong(p->hContext);
    a.ObjectCount = p->ObjectCount;
    a.ObjectHandleArray = p->ObjectHandleArray;
    memcpy(a.Reserved, p->Reserved, sizeof(a.Reserved));
    return EpiNt(D3DKMTWaitForSynchronizationObjectFromGpu(&a));
}
static HRESULT APIENTRY EpiWarpWaitFromCpuCb(HANDLE hDevice, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU* p)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.ObjectCount = p->ObjectCount;
    a.ObjectHandleArray = p->ObjectHandleArray;
    a.FenceValueArray = p->FenceValueArray;
    a.hAsyncEvent = p->hAsyncEvent;
    a.Flags = p->Flags;
    return EpiNt(D3DKMTWaitForSynchronizationObjectFromCpu(&a));
}
static HRESULT APIENTRY EpiWarpSignalFromCpuCb(HANDLE hDevice, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU* p)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU a = {};
    a.hDevice = EpiWarpDev(hDevice)->hKmt;
    a.ObjectCount = p->ObjectCount;
    a.ObjectHandleArray = p->ObjectHandleArray;
    a.FenceValueArray = p->FenceValueArray;
    return EpiNt(D3DKMTSignalSynchronizationObjectFromCpu(&a));
}

// Residency, priority and offer / reclaim are hints for WARP: its memory is ordinary system memory, and the runtime
// resources were made resident when they were created or opened.
static HRESULT APIENTRY EpiWarpMakeResidentCb(HANDLE, D3DDDI_MAKERESIDENT* p)
{
    p->PagingFenceValue = 0;
    p->NumBytesToTrim = 0;
    return S_OK;
}
static HRESULT APIENTRY EpiWarpEvictCb(HANDLE, D3DDDICB_EVICT* p) { p->NumBytesToTrim = 0; return S_OK; }
static HRESULT APIENTRY EpiWarpSetPriorityCb(HANDLE, D3DDDICB_SETPRIORITY*) { return S_OK; }
static HRESULT APIENTRY EpiWarpOfferCb(HANDLE, const D3DDDICB_OFFERALLOCATIONS*) { return S_OK; }
static HRESULT APIENTRY EpiWarpReclaimCb(HANDLE, const D3DDDICB_RECLAIMALLOCATIONS* p)
{
    for (UINT i = 0; p->pDiscarded != NULL && i < p->NumAllocations; ++i) { p->pDiscarded[i] = FALSE; }
    return S_OK;
}
static HRESULT APIENTRY EpiWarpReclaim2Cb(HANDLE, D3DDDICB_RECLAIMALLOCATIONS2* p)
{
    for (UINT i = 0; p->pDiscarded != NULL && i < p->NumAllocations; ++i) { p->pDiscarded[i] = FALSE; }
    p->PagingFenceValue = 0;
    return S_OK;
}
static HRESULT APIENTRY EpiWarpMarkerCb(HANDLE, const D3DDDICB_LOGUMDMARKER*) { return S_OK; }

static HRESULT APIENTRY EpiWarpSetDisplayModeCb(HANDLE hDevice, D3DDDICB_SETDISPLAYMODE* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    return w->D.Kt->pfnSetDisplayModeCb(w->D.hRtDevice.handle, p);
}

static void EpiWarpProfileDump(EPI_WARP_DEVICE* w, const char* Tag)
{
    if (g_Cfg.ProfileDdi == 0 || w == NULL) { return; }
    EpiLog("PROFILE[%s] draw=%ld idx=%ld inst=%ld idxInst=%ld disp=%ld clrRtv=%ld clrDsv=%ld clrView=%ld "
           "copy=%ld copyReg=%ld updSub=%ld res=%ld | sh(vs=%ld ps=%ld gs=%ld hs=%ld ds=%ld cs=%ld) | "
           "st(bl=%ld ds=%ld rs=%ld smp=%ld il=%ld) map(res=%ld dyn=%ld stg=%ld) fmts=%08lX:%08lX:%08lX:%08lX",
           Tag, w->ProfDraw, w->ProfDrawIdx, w->ProfDrawInst, w->ProfDrawIdxInst, w->ProfDispatch,
           w->ProfClearRtv, w->ProfClearDsv, w->ProfClearView, w->ProfCopy, w->ProfCopyReg, w->ProfUpdateSub, w->ProfResolve,
           w->ProfVs, w->ProfPs, w->ProfGs, w->ProfHs, w->ProfDs, w->ProfCs,
           w->ProfBlend, w->ProfDss, w->ProfRast, w->ProfSampler, w->ProfLayout,
           w->ProfMapRes, w->ProfMapDyn, w->ProfMapStg,
           (ULONG)w->ProfFmtBits[0], (ULONG)w->ProfFmtBits[1], (ULONG)w->ProfFmtBits[2], (ULONG)w->ProfFmtBits[3]);
}
static void EpiWarpNoteFmt(EPI_WARP_DEVICE* w, UINT Fmt)
{
    if (g_Cfg.ProfileDdi != 0 && Fmt < 128) { InterlockedOr(&w->ProfFmtBits[Fmt >> 5], 1L << (Fmt & 31)); }
}
static void APIENTRY EpiProfDraw(D3D10DDI_HDEVICE d, UINT a, UINT b) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDraw); w->F.pfnDraw(d, a, b); }
static void APIENTRY EpiProfDrawIdx(D3D10DDI_HDEVICE d, UINT a, UINT b, INT c) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDrawIdx); w->F.pfnDrawIndexed(d, a, b, c); }
static void APIENTRY EpiProfDrawInst(D3D10DDI_HDEVICE d, UINT a, UINT b, UINT c, UINT e) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDrawInst); w->F.pfnDrawInstanced(d, a, b, c, e); }
static void APIENTRY EpiProfDrawIdxInst(D3D10DDI_HDEVICE d, UINT a, UINT b, UINT c, INT e, UINT g) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDrawIdxInst); w->F.pfnDrawIndexedInstanced(d, a, b, c, e, g); }
static void APIENTRY EpiProfDispatch(D3D10DDI_HDEVICE d, UINT x, UINT y, UINT z) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDispatch); w->F.pfnDispatch(d, x, y, z); }
static void APIENTRY EpiProfClearRtv(D3D10DDI_HDEVICE d, D3D10DDI_HRENDERTARGETVIEW r, FLOAT c[4]) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfClearRtv); w->F.pfnClearRenderTargetView(d, r, c); }
static void APIENTRY EpiProfClearDsv(D3D10DDI_HDEVICE d, D3D10DDI_HDEPTHSTENCILVIEW v, UINT fl, FLOAT dp, UINT8 st) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfClearDsv); w->F.pfnClearDepthStencilView(d, v, fl, dp, st); }
static void APIENTRY EpiProfClearView(D3D10DDI_HDEVICE d, D3D11DDI_HANDLETYPE t, VOID* v, const FLOAT c[4], const D3D10_DDI_RECT* r, UINT n) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfClearView); w->F.pfnClearView(d, t, v, c, r, n); }
static void APIENTRY EpiProfCopy(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, D3D10DDI_HRESOURCE src) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfCopy); w->F.pfnResourceCopy(d, dst, src); }
static void APIENTRY EpiProfCopyReg(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT ds, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE src, UINT ss, const D3D10_DDI_BOX* b, UINT fl) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfCopyReg); w->F.pfnResourceCopyRegion(d, dst, ds, x, y, z, src, ss, b, fl); }
static void APIENTRY EpiProfUpdSub(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT ds, const D3D10_DDI_BOX* b, const VOID* p, UINT rp, UINT dp, UINT fl) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfUpdateSub); w->F.pfnResourceUpdateSubresourceUP(d, dst, ds, b, p, rp, dp, fl); }
static void APIENTRY EpiProfResolve(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE dst, UINT ds, D3D10DDI_HRESOURCE src, UINT ss, DXGI_FORMAT fmt) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfResolve); w->F.pfnResourceResolveSubresource(d, dst, ds, src, ss, fmt); }
static void APIENTRY EpiProfVs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* sig) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfVs); w->F.pfnCreateVertexShader(d, c, s, rs, sig); }
static void APIENTRY EpiProfPs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* sig) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfPs); w->F.pfnCreatePixelShader(d, c, s, rs, sig); }
static void APIENTRY EpiProfGs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* sig) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfGs); w->F.pfnCreateGeometryShader(d, c, s, rs, sig); }
static void APIENTRY EpiProfHs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* sig) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfHs); w->F.pfnCreateHullShader(d, c, s, rs, sig); }
static void APIENTRY EpiProfDs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* sig) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDs); w->F.pfnCreateDomainShader(d, c, s, rs, sig); }
static void APIENTRY EpiProfCs(D3D10DDI_HDEVICE d, const UINT* c, D3D10DDI_HSHADER s, D3D10DDI_HRTSHADER rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfCs); w->F.pfnCreateComputeShader(d, c, s, rs); }
static void APIENTRY EpiProfBlend(D3D10DDI_HDEVICE d, const D3D11_1_DDI_BLEND_DESC* b, D3D10DDI_HBLENDSTATE s, D3D10DDI_HRTBLENDSTATE rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfBlend); w->F.pfnCreateBlendState(d, b, s, rs); }
static void APIENTRY EpiProfDss(D3D10DDI_HDEVICE d, const D3D10_DDI_DEPTH_STENCIL_DESC* b, D3D10DDI_HDEPTHSTENCILSTATE s, D3D10DDI_HRTDEPTHSTENCILSTATE rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfDss); w->F.pfnCreateDepthStencilState(d, b, s, rs); }
static void APIENTRY EpiProfRast(D3D10DDI_HDEVICE d, const D3DWDDM2_0DDI_RASTERIZER_DESC* b, D3D10DDI_HRASTERIZERSTATE s, D3D10DDI_HRTRASTERIZERSTATE rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfRast); w->F.pfnCreateRasterizerState(d, b, s, rs); }
static void APIENTRY EpiProfSmp(D3D10DDI_HDEVICE d, const D3D10_DDI_SAMPLER_DESC* b, D3D10DDI_HSAMPLER s, D3D10DDI_HRTSAMPLER rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfSampler); w->F.pfnCreateSampler(d, b, s, rs); }
static void APIENTRY EpiProfIl(D3D10DDI_HDEVICE d, const D3D10DDIARG_CREATEELEMENTLAYOUT* b, D3D10DDI_HELEMENTLAYOUT s, D3D10DDI_HRTELEMENTLAYOUT rs) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfLayout); w->F.pfnCreateElementLayout(d, b, s, rs); }
static void APIENTRY EpiProfMapRes(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT sr, D3D10_DDI_MAP t, UINT fl, D3D10DDI_MAPPED_SUBRESOURCE* m) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfMapRes); w->F.pfnResourceMap(d, r, sr, t, fl, m); }
static void APIENTRY EpiProfMapDyn(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT sr, D3D10_DDI_MAP t, UINT fl, D3D10DDI_MAPPED_SUBRESOURCE* m) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfMapDyn); w->F.pfnDynamicResourceMapDiscard(d, r, sr, t, fl, m); }
static void APIENTRY EpiProfMapStg(D3D10DDI_HDEVICE d, D3D10DDI_HRESOURCE r, UINT sr, D3D10_DDI_MAP t, UINT fl, D3D10DDI_MAPPED_SUBRESOURCE* m) { EPI_WARP_DEVICE* w = EpiWarpByKey(d.pDrvPrivate); InterlockedIncrement(&w->ProfMapStg); w->F.pfnStagingResourceMap(d, r, sr, t, fl, m); }

static HRESULT APIENTRY EpiWarpPresentCb(HANDLE hDevice, DXGIDDICB_PRESENT* p)
{
    EPI_WARP_DEVICE* w = EpiWarpDev(hDevice);
    EPI_WARP_ALLOC src = {};
    const BOOL known = EpiWarpIsOuter(w, p->hSrcAllocation, &src);
    EpiWarpWait(w);
    DXGIDDICB_PRESENT a = {};
    a.hSrcAllocation = p->hSrcAllocation;
    a.hDstAllocation = p->hDstAllocation;
    a.pDXGIContext = p->pDXGIContext;
    a.hContext = w->D.hContext;
    const HRESULT hr = w->D.Dxgi->pfnPresentCb(w->D.hRtDevice.handle, &a);
    p->bOptimizeForComposition = a.bOptimizeForComposition;
    const LONG n = InterlockedIncrement(&w->Presents);
    if (g_Cfg.ProfileDdi != 0 && (n == 20 || n == 100 || (n % 300) == 0)) { EpiWarpProfileDump(w, "present"); }
    if (n <= 4 || (FAILED(hr) && n <= 64))
    {
        EpiLog("warp present #%ld src 0x%X (primary %d%s) dst 0x%X -> 0x%08X", n, p->hSrcAllocation, src.Primary,
               known ? "" : ", not ours", p->hDstAllocation, (UINT)hr);
    }
    return hr;
}

// ---- DDIs replaced in WARP's tables ----

static void APIENTRY EpiWarpCreateResource(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE* c,
                                           D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRtResource)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(hDevice.pDrvPrivate);
    EpiWarpNoteFmt(w, (UINT)c->Format);
    EPI_WARP_CREATE cr = { c, hResource.pDrvPrivate };
    EPI_WARP_CREATE* const outerCreate = t_WarpCreate;
    t_WarpCreate = &cr;
    if (c->pPrimaryDesc != NULL)
    {
        // The Basic Render driver has no display: WARP sees a presentable resource, the primary part stays here.
        D3D11DDIARG_CREATERESOURCE q = *c;
        q.pPrimaryDesc = NULL;
        q.BindFlags |= D3D10_DDI_BIND_PRESENT;
        w->F.pfnCreateResource(hDevice, &q, hResource, hRtResource);
    }
    else
    {
        w->F.pfnCreateResource(hDevice, c, hResource, hRtResource);
    }
    t_WarpCreate = outerCreate;
}

// epiumd_vk.dll copies a surface with a trailer only after its stamp has changed. WARP does not write stamps, so tell
// the other side that this surface may change without one.
static void EpiWarpMarkUnstamped(EPI_WARP_DEVICE* w, D3DKMT_HANDLE hAlloc, const EPI_UMD_ALLOC_DESC* ad)
{
    if (ad->Magic != EPI_UMD_ALLOC_MAGIC || !(ad->Flags & EPI_ALLOC_TRAILER) || ad->SizeBytes <= EPI_SURFACE_TRAILER_BYTES) { return; }
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = hAlloc;
    if (FAILED(w->D.Kt->pfnLock2Cb(w->D.hRtDevice.handle, &lk)) || lk.pData == NULL) { return; }
    BYTE* const end = static_cast<BYTE*>(lk.pData) + ((ad->SizeBytes + 0xFFFu) & ~0xFFFu);
    reinterpret_cast<EPI_SURFACE_TRAILER*>(end - EPI_SURFACE_TRAILER_BYTES)->Unstamped = 1;
    D3DDDICB_UNLOCK2 ul = {};
    ul.hAllocation = hAlloc;
    (void)w->D.Kt->pfnUnlock2Cb(w->D.hRtDevice.handle, &ul);
}

static void APIENTRY EpiWarpOpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE* o,
                                         D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRtResource)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(hDevice.pDrvPrivate);
    if (o->NumAllocations != 1 || o->pOpenAllocationInfo2 == NULL)
    {
        EpiLog("warp open: %u allocations -> E_INVALIDARG", o->NumAllocations);
        w->D.Um->pfnSetErrorCb(w->D.hRtCoreLayer, E_INVALIDARG);
        return;
    }
    const D3DDDI_OPENALLOCATIONINFO2& oi = o->pOpenAllocationInfo2[0];
    const EPI_WARP_RES_DESC* rd = static_cast<const EPI_WARP_RES_DESC*>(o->pPrivateDriverData);
    const EPI_UMD_ALLOC_DESC* ad = static_cast<const EPI_UMD_ALLOC_DESC*>(oi.pPrivateDriverData);
    EPI_WARP_BLOB blob = {};
    ULONG bytes = 0;
    if (rd != NULL && o->PrivateDriverDataSize == sizeof(*rd) && rd->Magic == EPI_WARP_RES_MAGIC)
    {
        blob = rd->Blob;
        bytes = blob.Bytes;
    }
    else if (!w->OwnKmd && oi.pPrivateDriverData != NULL && oi.PrivateDriverDataSize == sizeof(blob))
    {
        blob = *static_cast<const EPI_WARP_BLOB*>(oi.pPrivateDriverData);
        bytes = blob.Bytes;
    }
    else if (ad != NULL && oi.PrivateDriverDataSize == sizeof(*ad) && ad->Magic == EPI_UMD_ALLOC_MAGIC)
    {
        // A standard allocation of the KMD (shared primary, GDI surface): describe it as WARP would.
        blob.Dim = D3D10DDIRESOURCE_TEXTURE2D;
        blob.Width = ad->Width;
        blob.Height = ad->Height;
        blob.Depth = 1;
        blob.Format = (ad->Format == D3DDDIFMT_X8R8G8B8) ? DXGI_FORMAT_B8G8R8X8_UNORM
                    : (ad->Format == D3DDDIFMT_A8B8G8R8) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        blob.Pitch = EpiSurfacePitch32(ad->Width);
        blob.Bytes = blob.Pitch * EpiSurfaceRows(ad->Height);
        if (ad->Pitch != blob.Pitch || ((ad->SizeBytes + 0xFFFu) & ~0xFFFu) < blob.Bytes)
        {
            // Not the kernel driver this DLL was built with: the surface would shear or WARP would leave the mapping.
            EpiLog("warp open hAlloc 0x%X %ux%u: kernel pitch %u bytes 0x%X, WARP needs %u and 0x%X -> E_INVALIDARG",
                   oi.hAllocation, ad->Width, ad->Height, ad->Pitch, ad->SizeBytes, blob.Pitch, blob.Bytes);
            w->D.Um->pfnSetErrorCb(w->D.hRtCoreLayer, E_INVALIDARG);
            return;
        }
        blob.ArraySize = blob.MipLevels = blob.Samples = 1;
        blob.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
        blob.Rest[10] = 0x00280080;
        bytes = blob.Bytes;
    }
    else
    {
        EpiLog("warp open hAlloc 0x%X: unknown private data (%u, %u bytes) -> E_INVALIDARG", oi.hAllocation,
               o->PrivateDriverDataSize, oi.PrivateDriverDataSize);
        w->D.Um->pfnSetErrorCb(w->D.hRtCoreLayer, E_INVALIDARG);
        return;
    }
    const HRESULT hrRes = EpiMakeResident(&w->D, oi.hAllocation);
    if (ad != NULL && oi.PrivateDriverDataSize == sizeof(*ad)) { EpiWarpMarkUnstamped(w, oi.hAllocation, ad); }
    EpiWarpNoteFmt(w, blob.Format);
    const EPI_WARP_ALLOC t = { NULL, oi.hAllocation, hRtResource.handle, hResource.pDrvPrivate, bytes, FALSE, TRUE, TRUE };
    if (!EpiWarpTrack(w, &t)) { w->D.Um->pfnSetErrorCb(w->D.hRtCoreLayer, E_OUTOFMEMORY); return; }
    const BOOL isKmdSurface = !(rd != NULL && o->PrivateDriverDataSize == sizeof(*rd) && rd->Magic == EPI_WARP_RES_MAGIC) && w->OwnKmd;
    static volatile LONG s_Opens;
    if (InterlockedIncrement(&s_Opens) <= 16 || FAILED(hrRes))
    {
        EpiLog("warp open hAlloc 0x%X %ux%u fmt %u pitch %u resident 0x%08X%s", oi.hAllocation, blob.Width, blob.Height,
               blob.Format, blob.Pitch, (UINT)hrRes, isKmdSurface ? " (KMD surface)" : "");
    }
    D3DDDI_OPENALLOCATIONINFO2 qi = oi;
    qi.pPrivateDriverData = &blob;
    qi.PrivateDriverDataSize = sizeof(blob);
    D3D10DDIARG_OPENRESOURCE q = *o;
    q.pOpenAllocationInfo2 = &qi;
    q.pPrivateDriverData = NULL;
    q.PrivateDriverDataSize = 0;
    w->F.pfnOpenResource(hDevice, &q, hResource, hRtResource);
}

static BOOL APIENTRY EpiWarpFlush(D3D10DDI_HDEVICE hDevice, UINT ContextType, UINT Flags)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(hDevice.pDrvPrivate);
    const BOOL r = w->F.pfnFlush(hDevice, ContextType, Flags);
    InterlockedIncrement(&w->Flushes);
    if (w->OuterAllocs > 0) { EpiWarpWait(w); }   // another process may read a shared surface after this returns
    return r;
}

// The runtime asks for profile markers while somebody traces DxgKrnl (PresentMon, GPUView). WARP then allocates a GPU
// history buffer, which dxgkrnl only allows on devices the runtime made itself (v157 ETW "Driver asking for history
// buffer, but device history buffer creation is disabled"), and removes the device when that fails: leave the mode off.
static void APIENTRY EpiWarpSetMarkerMode(D3D10DDI_HDEVICE, D3DWDDM1_3DDI_MARKER_TYPE, UINT) {}

static void APIENTRY EpiWarpDestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(hDevice.pDrvPrivate);
    if (w == NULL) { return; }
    EpiWarpWait(w);
    EpiWarpProfileDump(w, "destroy");
    EpiLog("warp DestroyDevice outer allocations %ld (total %ld) presents %ld flushes %ld submits %ld waits %ld failed %ld",
           w->OuterAllocs, w->OuterTotal, w->Presents, w->Flushes, w->Submits, w->Waits, w->WaitFails);
    w->F.pfnDestroyDevice(hDevice);
    AcquireSRWLockExclusive(&g_WarpDevicesLock);
    for (EPI_WARP_DEVICE** pp = &g_WarpDevices; *pp != NULL; pp = &(*pp)->Next)
    {
        if (*pp == w) { *pp = w->Next; break; }
    }
    ReleaseSRWLockExclusive(&g_WarpDevicesLock);
    EpiDestroyContext20(&w->D);
    D3DKMT_DESTROYDEVICE dd = { w->hKmt };
    (void)D3DKMTDestroyDevice(&dd);
    while (w->Allocs != NULL)
    {
        EPI_WARP_ALLOC* a = w->Allocs;
        w->Allocs = a->Next;
        HeapFree(GetProcessHeap(), 0, a);
    }
    HeapFree(GetProcessHeap(), 0, w);
}

// WARP implements pfnPresent1 only (pfnPresent stays NULL, as the runtime sees it with WARP itself). DXGI may hand over
// several surfaces (LogonUI sends two); the kernel present takes one source (section 9.21.94).
static HRESULT APIENTRY EpiWarpDxgiPresent1(DXGI_DDI_ARG_PRESENT1* p)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(reinterpret_cast<void*>(p->hDevice));
    p->BackBufferMultiplicity = 1;
    if (p->SurfacesToPresent == 0) { return S_OK; }
    DXGI_DDI_ARG_PRESENT1 a = *p;
    a.SurfacesToPresent = 1;
    return w->X.pfnPresent1(&a);
}

static HRESULT APIENTRY EpiWarpDxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* p)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(reinterpret_cast<void*>(p->hDevice));
    D3DDDICB_SETDISPLAYMODE a = {};
    a.hPrimaryAllocation = EpiWarpAllocOf(w, p->hResource);
    if (a.hPrimaryAllocation == 0) { EpiLog("warp SetDisplayMode: no allocation -> E_INVALIDARG"); return E_INVALIDARG; }
    const HRESULT hr = w->D.Kt->pfnSetDisplayModeCb(w->D.hRtDevice.handle, &a);
    EpiLog("warp SetDisplayMode hAlloc 0x%X -> 0x%08X", a.hPrimaryAllocation, (UINT)hr);
    return hr;
}

// Resource i takes the allocation of resource i + 1, the last one takes the first (WARP moves its own handles the same
// way; the runtime resource that owns the kernel allocation does not change).
static HRESULT APIENTRY EpiWarpDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES* p)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(reinterpret_cast<void*>(p->hDevice));
    const HRESULT hr = w->X.pfnRotateResourceIdentities(p);
    if (FAILED(hr) || p->Resources < 2) { return hr; }
    AcquireSRWLockExclusive(&w->Lock);
    for (EPI_WARP_ALLOC* a = w->Allocs; a != NULL; a = a->Next)
    {
        for (UINT i = 0; i < p->Resources; ++i)
        {
            if (a->hDrv != reinterpret_cast<void*>(p->pResources[i])) { continue; }
            a->hDrv = reinterpret_cast<void*>(p->pResources[(i + p->Resources - 1) % p->Resources]);
            break;
        }
    }
    ReleaseSRWLockExclusive(&w->Lock);
    return hr;
}

static HRESULT APIENTRY EpiWarpDxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE* p)
{
    EPI_WARP_DEVICE* w = EpiWarpByKey(reinterpret_cast<void*>(p->hDevice));
    const HRESULT hr = w->X.pfnResolveSharedResource(p);
    EpiWarpWait(w);
    return hr;
}

// ---- adapter ----

static HRESULT APIENTRY EpiWarpQueryAdapterInfoCb(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO* p)
{
    D3DKMT_QUERYADAPTERINFO q = {};
    q.hAdapter = static_cast<EPI_UMD_ADAPTER*>(hAdapter)->WarpKmt;
    q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    q.pPrivateDriverData = p->pPrivateDriverData;
    q.PrivateDriverDataSize = p->PrivateDriverDataSize;
    return EpiNt(D3DKMTQueryAdapterInfo(&q));
}
static HRESULT APIENTRY EpiWarpNoAdapterCb() { return E_NOTIMPL; }

// Opens the Basic Render adapter: the software device that renders and has no display.
static HRESULT EpiWarpFindAdapter(EPI_UMD_ADAPTER* a)
{
    D3DKMT_ADAPTERINFO list[16] = {};
    D3DKMT_ENUMADAPTERS2 e = {};
    e.NumAdapters = ARRAYSIZE(list);
    e.pAdapters = list;
    const NTSTATUS st = D3DKMTEnumAdapters2(&e);
    if (st < 0) { EpiLog("warp D3DKMTEnumAdapters2 -> 0x%08X", (UINT)st); return EpiNt(st); }
    for (ULONG i = 0; i < e.NumAdapters && i < ARRAYSIZE(list); ++i)
    {
        D3DKMT_ADAPTERTYPE t = {};
        D3DKMT_QUERYADAPTERINFO q = {};
        q.hAdapter = list[i].hAdapter;
        q.Type = KMTQAITYPE_ADAPTERTYPE;
        q.pPrivateDriverData = &t;
        q.PrivateDriverDataSize = sizeof(t);
        if (a->WarpKmt == 0 && D3DKMTQueryAdapterInfo(&q) >= 0 && t.RenderSupported && t.SoftwareDevice &&
            !t.IndirectDisplayDevice)
        {
            a->WarpKmt = list[i].hAdapter;
            continue;
        }
        D3DKMT_CLOSEADAPTER c = { list[i].hAdapter };
        (void)D3DKMTCloseAdapter(&c);
    }
    if (a->WarpKmt == 0) { EpiLog("warp: no Basic Render adapter among %u", e.NumAdapters); return E_FAIL; }
    return S_OK;
}

static void EpiWarpClose(EPI_UMD_ADAPTER* a)
{
    if (a->WarpOpen && a->WarpFuncs.pfnCloseAdapter != NULL) { (void)a->WarpFuncs.pfnCloseAdapter(a->hWarp); }
    a->WarpOpen = FALSE;
    if (a->WarpKmt != 0)
    {
        D3DKMT_CLOSEADAPTER c = { a->WarpKmt };
        (void)D3DKMTCloseAdapter(&c);
        a->WarpKmt = 0;
    }
}

static HRESULT EpiWarpOpen(EPI_UMD_ADAPTER* a, const D3D10DDIARG_OPENADAPTER* p)
{
    typedef HRESULT(APIENTRY * OPEN)(D3D10DDIARG_OPENADAPTER*);
    HRESULT hr = EpiWarpFindAdapter(a);
    if (FAILED(hr)) { return hr; }
    // Never unloaded: DXGI and D3D11 keep it for the life of the process as well.
    const HMODULE m = LoadLibraryExW(L"d3d10warp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const OPEN open = (m != NULL) ? reinterpret_cast<OPEN>(GetProcAddress(m, "OpenAdapter10_2")) : NULL;
    if (open == NULL)
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        EpiLog("warp: d3d10warp.dll %p -> 0x%08X", m, (UINT)hr);
        EpiWarpClose(a);
        return FAILED(hr) ? hr : E_FAIL;
    }
    void** cb = reinterpret_cast<void**>(&a->WarpCb);
    for (size_t i = 0; i < sizeof(a->WarpCb) / sizeof(void*); ++i) { cb[i] = reinterpret_cast<void*>(&EpiWarpNoAdapterCb); }
    a->WarpCb.pfnQueryAdapterInfoCb = EpiWarpQueryAdapterInfoCb;
    D3D10DDIARG_OPENADAPTER q = *p;
    q.hRTAdapter.handle = a;
    q.pAdapterCallbacks = &a->WarpCb;
    q.pAdapterFuncs_2 = &a->WarpFuncs;
    q.hAdapter.pDrvPrivate = NULL;
    hr = open(&q);
    if (FAILED(hr)) { EpiLog("warp OpenAdapter10_2 -> 0x%08X", (UINT)hr); EpiWarpClose(a); return hr; }
    a->hWarp = q.hAdapter;
    a->WarpOpen = TRUE;
    return S_OK;
}

static HRESULT EpiWarpCreateDevice(EPI_UMD_ADAPTER* a, D3D10DDIARG_CREATEDEVICE* p)
{
    EPI_WARP_DEVICE* w = static_cast<EPI_WARP_DEVICE*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*w)));
    if (w == NULL) { return E_OUTOFMEMORY; }
    InitializeSRWLock(&w->Lock);
    w->Key = p->hDrvDevice.pDrvPrivate;
    w->OwnKmd = (SUCCEEDED(a->InfoHr) && a->Info.Magic == EPI_UMD_INFO_MAGIC) ? TRUE : FALSE;
    w->D.Magic = 0x56445045;
    w->D.Adapter = a;
    w->D.hRtDevice = p->hRTDevice;
    w->D.Kt = p->pKTCallbacks;
    w->D.hRtCoreLayer = p->hRTCoreLayer;
    w->D.Um = p->p11UMCallbacks;
    w->D.Um20 = p->pWDDM2_0UMCallbacks;
    w->D.Dxgi = p->DXGIBaseDDI.pDXGIBaseCallbacks;
    w->D.DevTable = 2;
    w->D.DxgiTable = 3;
    D3DKMT_CREATEDEVICE cd = {};
    cd.hAdapter = a->WarpKmt;
    HRESULT hr = EpiNt(D3DKMTCreateDevice(&cd));
    if (FAILED(hr))
    {
        EpiLog("warp D3DKMTCreateDevice -> 0x%08X", (UINT)hr);
        HeapFree(GetProcessHeap(), 0, w);
        return hr;
    }
    w->hKmt = cd.hDevice;
    EpiCreateContext20(&w->D);

    EPI_WARP_FILL<(int)(sizeof(w->Kt) / sizeof(void*)) - 1>::Do(reinterpret_cast<void**>(&w->Kt));
    w->Kt.pfnAllocateCb = EpiWarpAllocateCb;
    w->Kt.pfnDeallocateCb = EpiWarpDeallocateCb;
    w->Kt.pfnDeallocate2Cb = EpiWarpDeallocate2Cb;
    w->Kt.pfnLockCb = EpiWarpLockCb;
    w->Kt.pfnUnlockCb = EpiWarpUnlockCb;
    w->Kt.pfnLock2Cb = EpiWarpLock2Cb;
    w->Kt.pfnUnlock2Cb = EpiWarpUnlock2Cb;
    w->Kt.pfnEscapeCb = EpiWarpEscapeCb;
    w->Kt.pfnCreatePagingQueueCb = EpiWarpCreatePagingQueueCb;
    w->Kt.pfnDestroyPagingQueueCb = EpiWarpDestroyPagingQueueCb;
    w->Kt.pfnCreateContextVirtualCb = EpiWarpCreateContextVirtualCb;
    w->Kt.pfnDestroyContextCb = EpiWarpDestroyContextCb;
    w->Kt.pfnCreateSynchronizationObject2Cb = EpiWarpCreateSync2Cb;
    w->Kt.pfnDestroySynchronizationObjectCb = EpiWarpDestroySyncCb;
    w->Kt.pfnSubmitCommandCb = EpiWarpSubmitCommandCb;
    w->Kt.pfnSignalSynchronizationObjectFromGpu2Cb = EpiWarpSignalFromGpu2Cb;
    w->Kt.pfnSignalSynchronizationObjectFromGpuCb = EpiWarpSignalFromGpuCb;
    w->Kt.pfnWaitForSynchronizationObjectFromGpuCb = EpiWarpWaitFromGpuCb;
    w->Kt.pfnWaitForSynchronizationObjectFromCpuCb = EpiWarpWaitFromCpuCb;
    w->Kt.pfnSignalSynchronizationObjectFromCpuCb = EpiWarpSignalFromCpuCb;
    w->Kt.pfnMakeResidentCb = EpiWarpMakeResidentCb;
    w->Kt.pfnEvictCb = EpiWarpEvictCb;
    w->Kt.pfnSetPriorityCb = EpiWarpSetPriorityCb;
    w->Kt.pfnOfferAllocationsCb = EpiWarpOfferCb;
    w->Kt.pfnReclaimAllocationsCb = EpiWarpReclaimCb;
    w->Kt.pfnReclaimAllocations2Cb = EpiWarpReclaim2Cb;
    w->Kt.pfnLogUMDMarkerCb = EpiWarpMarkerCb;
    w->Kt.pfnSetDisplayModeCb = EpiWarpSetDisplayModeCb;
    // State refresh and error callbacks go straight to the runtime (WARP gets its core layer handle).
    w->Um = *p->pWDDM2_0UMCallbacks;
    w->Um.pfnCreateContextCb = EpiWarpCreateContextUm;
    w->Um.pfnCreateContextVirtualCb = EpiWarpCreateContextVirtualUm;
    w->Dx.pfnPresentCb = EpiWarpPresentCb;

    AcquireSRWLockExclusive(&g_WarpDevicesLock);
    w->Next = g_WarpDevices;
    g_WarpDevices = w;
    ReleaseSRWLockExclusive(&g_WarpDevicesLock);

    D3D10DDIARG_CREATEDEVICE q = *p;
    q.hRTDevice.handle = w;
    q.pKTCallbacks = &w->Kt;
    q.pWDDM2_0UMCallbacks = &w->Um;
    q.DXGIBaseDDI.pDXGIBaseCallbacks = &w->Dx;
    hr = a->WarpFuncs.pfnCreateDevice(a->hWarp, &q);
    if (FAILED(hr))
    {
        EpiLog("warp CreateDevice Interface=0x%08X Version=0x%08X -> 0x%08X", p->Interface, p->Version, (UINT)hr);
        AcquireSRWLockExclusive(&g_WarpDevicesLock);
        for (EPI_WARP_DEVICE** pp = &g_WarpDevices; *pp != NULL; pp = &(*pp)->Next)
        {
            if (*pp == w) { *pp = w->Next; break; }
        }
        ReleaseSRWLockExclusive(&g_WarpDevicesLock);
        EpiDestroyContext20(&w->D);
        D3DKMT_DESTROYDEVICE dd = { w->hKmt };
        (void)D3DKMTDestroyDevice(&dd);
        HeapFree(GetProcessHeap(), 0, w);
        return hr;
    }
    D3DWDDM2_0DDI_DEVICEFUNCS* f = p->pWDDM2_0DeviceFuncs;
    w->F = *f;
    f->pfnCreateResource = EpiWarpCreateResource;
    f->pfnOpenResource = EpiWarpOpenResource;
    f->pfnFlush = EpiWarpFlush;
    f->pfnDestroyDevice = EpiWarpDestroyDevice;
    f->pfnCheckDirectFlipSupport = EpiCheckDirectFlipSupport;
    f->pfnSetMarkerMode = EpiWarpSetMarkerMode;
    if (g_Cfg.ProfileDdi != 0)
    {
        if (f->pfnDraw) f->pfnDraw = EpiProfDraw;
        if (f->pfnDrawIndexed) f->pfnDrawIndexed = EpiProfDrawIdx;
        if (f->pfnDrawInstanced) f->pfnDrawInstanced = EpiProfDrawInst;
        if (f->pfnDrawIndexedInstanced) f->pfnDrawIndexedInstanced = EpiProfDrawIdxInst;
        if (f->pfnDispatch) f->pfnDispatch = EpiProfDispatch;
        if (f->pfnClearRenderTargetView) f->pfnClearRenderTargetView = EpiProfClearRtv;
        if (f->pfnClearDepthStencilView) f->pfnClearDepthStencilView = EpiProfClearDsv;
        if (f->pfnClearView) f->pfnClearView = EpiProfClearView;
        if (f->pfnResourceCopy) f->pfnResourceCopy = EpiProfCopy;
        if (f->pfnResourceCopyRegion) f->pfnResourceCopyRegion = EpiProfCopyReg;
        if (f->pfnResourceUpdateSubresourceUP) f->pfnResourceUpdateSubresourceUP = EpiProfUpdSub;
        if (f->pfnResourceResolveSubresource) f->pfnResourceResolveSubresource = EpiProfResolve;
        if (f->pfnCreateVertexShader) f->pfnCreateVertexShader = EpiProfVs;
        if (f->pfnCreatePixelShader) f->pfnCreatePixelShader = EpiProfPs;
        if (f->pfnCreateGeometryShader) f->pfnCreateGeometryShader = EpiProfGs;
        if (f->pfnCreateHullShader) f->pfnCreateHullShader = EpiProfHs;
        if (f->pfnCreateDomainShader) f->pfnCreateDomainShader = EpiProfDs;
        if (f->pfnCreateComputeShader) f->pfnCreateComputeShader = EpiProfCs;
        if (f->pfnCreateBlendState) f->pfnCreateBlendState = EpiProfBlend;
        if (f->pfnCreateDepthStencilState) f->pfnCreateDepthStencilState = EpiProfDss;
        if (f->pfnCreateRasterizerState) f->pfnCreateRasterizerState = EpiProfRast;
        if (f->pfnCreateSampler) f->pfnCreateSampler = EpiProfSmp;
        if (f->pfnCreateElementLayout) f->pfnCreateElementLayout = EpiProfIl;
        if (f->pfnResourceMap) f->pfnResourceMap = EpiProfMapRes;
        if (f->pfnDynamicResourceMapDiscard) f->pfnDynamicResourceMapDiscard = EpiProfMapDyn;
        if (f->pfnStagingResourceMap) f->pfnStagingResourceMap = EpiProfMapStg;
    }
    DXGI1_4_DDI_BASE_FUNCTIONS* x = p->DXGIBaseDDI.pDXGIDDIBaseFunctions5;
    w->X = *x;
    x->pfnSetDisplayMode = EpiWarpDxgiSetDisplayMode;
    if (x->pfnPresent1 != NULL) { x->pfnPresent1 = EpiWarpDxgiPresent1; }
    if (x->pfnRotateResourceIdentities != NULL) { x->pfnRotateResourceIdentities = EpiWarpDxgiRotate; }
    if (x->pfnResolveSharedResource != NULL) { x->pfnResolveSharedResource = EpiWarpDxgiResolveShared; }
    EpiLog("CreateDevice Interface=0x%08X Version=0x%08X Flags=0x%08X -> S_OK (WARP on Epinephrine surfaces, context %p)",
           p->Interface, p->Version, *reinterpret_cast<const UINT*>(&p->Flags), w->D.hContext);
    return S_OK;
}
