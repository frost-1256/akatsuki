// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD - Heaps, Resources, KMD surfaces, Descriptors & Fences.
// Included by epiumd12_vk_dev.cpp.

static uint32_t FindMemType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t typeBits, VkMemoryPropertyFlags req)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & req) == req) return i;
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (typeBits & (1u << i)) return i;
    }
    return 0;
}

static HRESULT WaitPagingFence(EpiVk12Device* d, HRESULT hr, UINT64 value)
{
    const bool isPending = (hr == E_PENDING || hr == (HRESULT)0x00000103L);
    if (!isPending && FAILED(hr)) return hr;
    if (value == 0) return isPending ? S_OK : hr;
    if (d->pagingFenceCpu && *d->pagingFenceCpu >= value) {
        MemoryBarrier();
        return S_OK;
    }
    if (!d->hPagingFence || !d->kt || !d->kt->pfnWaitForSynchronizationObjectFromCpuCb) return isPending ? E_FAIL : hr;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
    w.ObjectCount = 1;
    w.ObjectHandleArray = &d->hPagingFence;
    w.FenceValueArray = &value;
    const HRESULT waitHr = d->kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
    MemoryBarrier();
    return SUCCEEDED(waitHr) ? S_OK : waitHr;
}

static HRESULT MakeKmdAllocResident(EpiVk12Device* d, D3DKMT_HANDLE hAlloc)
{
    if (!d->hPagingQueue || !d->kt->pfnMakeResidentCb || !hAlloc) return S_FALSE;
    D3DDDI_MAKERESIDENT mr = {};
    mr.hPagingQueue = d->hPagingQueue;
    mr.NumAllocations = 1;
    mr.AllocationList = &hAlloc;
    mr.Flags.MustSucceed = 1;
    const HRESULT hr = d->kt->pfnMakeResidentCb(d->hRtDevice.handle, &mr);
    return WaitPagingFence(d, hr, mr.PagingFenceValue);
}

static HRESULT MapKmdGpuVa(EpiVk12Device* d, D3DKMT_HANDLE hAlloc, uint64_t bytes, D3DGPU_VIRTUAL_ADDRESS* va)
{
    *va = 0;
    if (!d->hPagingQueue || !d->kt->pfnMapGpuVirtualAddressCb || !hAlloc || !bytes) return S_FALSE;
    D3DDDI_MAPGPUVIRTUALADDRESS m = {};
    m.hPagingQueue = d->hPagingQueue;
    m.hAllocation = hAlloc;
    m.SizeInPages = (bytes + 0xFFFu) / 0x1000u;
    m.Protection.Write = 1;
    const HRESULT mapHr = d->kt->pfnMapGpuVirtualAddressCb(d->hRtDevice.handle, &m);
    const HRESULT hr = WaitPagingFence(d, mapHr, m.PagingFenceValue);
    if (SUCCEEDED(hr)) *va = m.VirtualAddress;
    return hr;
}

static uint8_t* LockKmdAlloc(EpiVk12Device* d, D3DKMT_HANDLE hAlloc)
{
    if (!d->kt->pfnLock2Cb || !hAlloc) return nullptr;
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = hAlloc;
    const HRESULT hr = d->kt->pfnLock2Cb(d->hRtDevice.handle, &lk);
    if (SUCCEEDED(hr) && lk.pData) return static_cast<uint8_t*>(lk.pData);
    EpiVk12Log("Lock2Cb hAlloc=0x%X -> 0x%08X", hAlloc, (UINT)hr);
    return nullptr;
}

static D3DDDIFORMAT EpiVk12DdiFormat(DXGI_FORMAT f)
{
    switch (f) {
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

static bool ImportKmdGpuVaBuffer(EpiVk12Device* d, EpiVk12Resource* r, uint64_t bytes)
{
    if (!r->kmdGpuVa || !bytes || r->kmdCached) return false;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &r->kmdBuf);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetBufferMemoryRequirements(d->dev, r->kmdBuf, &mr);
        VkImportEpinephrineGpuVaInfoEPI imp = {};
        imp.sType = VK_STRUCTURE_TYPE_IMPORT_EPINEPHRINE_GPUVA_INFO_EPI;
        imp.gpu_va = r->kmdGpuVa;
        imp.size_bytes = bytes;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.pNext = &imp;
        mai.allocationSize = mr.size > bytes ? mr.size : bytes;
        mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->kmdMem);
        if (vr == VK_SUCCESS) vr = d->vk.BindBufferMemory(d->dev, r->kmdBuf, r->kmdMem, 0);
    }
    if (vr == VK_SUCCESS) return true;
    EpiVk12Log("ImportKmdGpuVa va=0x%llX bytes=0x%llX -> %d",
               (unsigned long long)r->kmdGpuVa, (unsigned long long)bytes, (int)vr);
    if (r->kmdBuf) { d->vk.DestroyBuffer(d->dev, r->kmdBuf, nullptr); r->kmdBuf = VK_NULL_HANDLE; }
    if (r->kmdMem) { d->vk.FreeMemory(d->dev, r->kmdMem, nullptr); r->kmdMem = VK_NULL_HANDLE; }
    return false;
}

static bool AttachKmdSurface(EpiVk12Device* d, EpiVk12Resource* r, uint64_t allocBytes, bool hasTrailer, bool cpuVisible)
{
    const HRESULT hrRes = MakeKmdAllocResident(d, r->hAlloc);
    bool imported = false;
    if (SUCCEEDED(hrRes) && !r->kmdCached) {
        const HRESULT hrVa = MapKmdGpuVa(d, r->hAlloc, allocBytes, &r->kmdGpuVa);
        if (SUCCEEDED(hrVa) && r->kmdGpuVa) imported = ImportKmdGpuVaBuffer(d, r, allocBytes);
        else EpiVk12Log("MapKmdGpuVa hAlloc=0x%X -> 0x%08X", r->hAlloc, (UINT)hrVa);
    }
    if (cpuVisible && (hasTrailer || !imported)) r->kmdMap = LockKmdAlloc(d, r->hAlloc);
    if (hasTrailer && r->kmdMap && allocBytes >= EPI_SURFACE_TRAILER_BYTES) {
        r->trailer = reinterpret_cast<EPI_SURFACE_TRAILER*>(r->kmdMap + allocBytes - EPI_SURFACE_TRAILER_BYTES);
    }
    AcquireSRWLockExclusive(&d->devLock);
    d->kmdResources.push_back(r);
    ReleaseSRWLockExclusive(&d->devLock);
    return imported || r->kmdMap != nullptr;
}

static bool CreateKmdSurfaceAlloc(EpiVk12Device* d, EpiVk12Resource* r, bool isPrimary, bool isShared)
{
    if (!d->um22 || !d->um22->pfnAllocateCb || !r || r->hAlloc) return r && r->hAlloc != 0;
    const D3DDDIFORMAT ddiFmt = EpiVk12DdiFormat(r->desc.Format);
    if (ddiFmt == D3DDDIFMT_UNKNOWN) return false;

    const UINT w = (UINT)(r->desc.Width ? r->desc.Width : 1u);
    const UINT h = r->desc.Height ? r->desc.Height : 1u;
    const bool rgb32 = (r->fmtInfo.blockW == 1u && r->fmtInfo.blockBytes == 4u);
    const ULONG pitch = rgb32 ? EpiSurfacePitch32(w)
                              : (ULONG)EpiVk12AlignUp((uint64_t)w * (r->fmtInfo.blockBytes ? r->fmtInfo.blockBytes : 4u), 4u);
    const ULONG rows = rgb32 ? EpiSurfaceRows(h) : h;
    const ULONG rawBytes = pitch * rows;
    const ULONG pixelBytes = (rawBytes + 0xFFFu) & ~0xFFFu;
    if (pixelBytes == 0u) return false;

    EPI_VK12_WARP_RES_DESC rd = {};
    rd.Magic = EPI_VK12_WARP_MAGIC;
    rd.Bytes = sizeof(rd);
    rd.Blob.Dim = 3u; // D3D10DDIRESOURCE_TEXTURE2D
    rd.Blob.Width = w;
    rd.Blob.Height = h;
    rd.Blob.Depth = 1u;
    rd.Blob.Format = (UINT)r->desc.Format;
    rd.Blob.Pitch = pitch;
    rd.Blob.Bytes = rawBytes;
    rd.Blob.ArraySize = 1u;
    rd.Blob.MipLevels = 1u;
    rd.Blob.Usage = 0u; // D3D10_DDI_USAGE_DEFAULT
    rd.Blob.BindFlags = 0x28u; // D3D10_DDI_BIND_SHADER_RESOURCE (0x08) | D3D10_DDI_BIND_RENDER_TARGET (0x20)
    rd.Blob.Samples = 1u;
    rd.Blob.Rest[10] = 0x00280080u;

    // Match epiumd_vk & epi_wddm (wddm/objects.inc) segment rules:
    // - Primary surfaces live in non-CPU-visible VidMem (required by dxgkrnl for shareable primaries & DirectFlip).
    // - Non-primary shared surfaces live in uncached CPU-visible Aperture with EPI_SURFACE_TRAILER so DWM/WARP
    //   and Turnip share them cleanly with stamp-based coherence.
    auto tryAlloc = [&](bool usePrimary, EPI_VK12_ALLOC_DESC& outAd, D3D12DDI_ALLOCATION_INFO_0022& outAi,
                        D3D12DDICB_ALLOCATE_0022& outAlloc) -> HRESULT {
        outAd = {};
        outAd.Magic = EPI_VK12_ALLOC_MAGIC;
        outAd.Flags = (usePrimary ? EPI_VK12_ALLOC_PRIMARY : (EPI_VK12_ALLOC_CPUVIS | EPI_VK12_ALLOC_TRAILER)) |
                      (isShared ? EPI_VK12_ALLOC_SHARED : 0u);
        outAd.Width = w;
        outAd.Height = h;
        outAd.Pitch = pitch;
        outAd.Format = ddiFmt;
        outAd.SizeBytes = pixelBytes + (usePrimary ? 0u : EPI_SURFACE_TRAILER_BYTES);

        outAi = {};
        outAi.pPrivateDriverData = &outAd;
        outAi.PrivateDriverDataSize = sizeof(outAd);
        if (usePrimary) outAi.Flags |= D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY;

        outAlloc = {};
        outAlloc.pPrivateDriverData = &rd;
        outAlloc.PrivateDriverDataSize = sizeof(rd);
        outAlloc.hResource = r->hRt.handle;
        outAlloc.NumAllocations = 1;
        outAlloc.pAllocationInfo = &outAi;
        return d->um22->pfnAllocateCb(d->hRtDevice, &outAlloc);
    };

    EPI_VK12_ALLOC_DESC ad = {};
    D3D12DDI_ALLOCATION_INFO_0022 ai = {};
    D3D12DDICB_ALLOCATE_0022 alloc = {};
    bool usedPrimary = isPrimary;
    HRESULT hr = tryAlloc(usedPrimary, ad, ai, alloc);
    if ((FAILED(hr) || !ai.hAllocation) && usedPrimary) {
        EpiVk12Log("pfnAllocateCb primary %ux%u fmt=%u -> 0x%08X; retrying shared aperture",
                   w, h, (UINT)r->desc.Format, (UINT)hr);
        usedPrimary = false;
        hr = tryAlloc(false, ad, ai, alloc);
    }
    if (FAILED(hr) || !ai.hAllocation) {
        EpiVk12Log("pfnAllocateCb %ux%u fmt=%u prim=%d sh=%d bytes=0x%X -> 0x%08X",
                   w, h, (UINT)r->desc.Format, (int)usedPrimary, (int)isShared, ad.SizeBytes, (UINT)hr);
        return false;
    }

    r->hAlloc = ai.hAllocation;
    r->hKMResource = alloc.hKMResource;
    r->kmdPitch = pitch;
    r->kmdBytes = pixelBytes;
    r->kmdAllocBytes = ad.SizeBytes;
    r->isPrimary = usedPrimary;
    r->isShared = isShared;

    const bool hasTrailer = !usedPrimary;
    const bool cpuVisible = !usedPrimary;
    const bool usable = AttachKmdSurface(d, r, ad.SizeBytes, hasTrailer, cpuVisible);
    EpiVk12LogVerbose("CreateKmdSurface %ux%u fmt=%u pitch=%u prim=%d sh=%d hAlloc=0x%X va=0x%llX imp=%d trailer=%d ok=%d",
                      w, h, (UINT)r->desc.Format, pitch, (int)usedPrimary, (int)isShared,
                      r->hAlloc, (unsigned long long)r->kmdGpuVa,
                      (int)(r->kmdBuf != VK_NULL_HANDLE), (int)(r->trailer != nullptr), (int)usable);
    return usable;
}

static uint64_t AllocSyntheticVa(EpiVk12Device* d, uint64_t sizeBytes)
{
    AcquireSRWLockExclusive(&d->devLock);
    const uint64_t va = d->nextSyntheticVa;
    d->nextSyntheticVa += EpiVk12AlignUp(sizeBytes ? sizeBytes : EPI_VK12_RESOURCE_ALIGN, EPI_VK12_RESOURCE_ALIGN);
    ReleaseSRWLockExclusive(&d->devLock);
    return va;
}

static void RegisterBufferVa(EpiVk12Device* d, uint64_t baseVa, uint64_t sizeBytes, VkBuffer buf)
{
    if (!d || !baseVa || !sizeBytes || !buf) return;
    AcquireSRWLockExclusive(&d->devLock);
    d->vaRanges.push_back({ baseVa, sizeBytes, buf });
    ReleaseSRWLockExclusive(&d->devLock);
}

static void UnregisterBufferVa(EpiVk12Device* d, VkBuffer buf)
{
    if (!d || !buf) return;
    AcquireSRWLockExclusive(&d->devLock);
    for (size_t i = 0; i < d->vaRanges.size(); ++i) {
        if (d->vaRanges[i].buf == buf) {
            d->vaRanges[i] = d->vaRanges.back();
            d->vaRanges.pop_back();
            break;
        }
    }
    ReleaseSRWLockExclusive(&d->devLock);
}

static bool ResolveGpuVaToBuffer(EpiVk12Device* d, uint64_t gpuVa,
                                 VkBuffer* outBuf, VkDeviceSize* outOffset, VkDeviceSize* outRemaining)
{
    if (!d || !gpuVa) return false;
    AcquireSRWLockShared(&d->devLock);
    for (const auto& r : d->vaRanges) {
        if (gpuVa >= r.baseVa && (gpuVa - r.baseVa) < r.sizeBytes) {
            const uint64_t off = gpuVa - r.baseVa;
            if (outBuf) *outBuf = r.buf;
            if (outOffset) *outOffset = off;
            if (outRemaining) *outRemaining = r.sizeBytes - off;
            ReleaseSRWLockShared(&d->devLock);
            return true;
        }
    }
    ReleaseSRWLockShared(&d->devLock);
    return false;
}

static bool CreateVkBufferFor(EpiVk12Device* d, uint64_t bytes, bool hostVisible, bool readback,
                              VkBuffer* outBuf, VkDeviceMemory* outMem, uint64_t* outGpuVa, uint8_t** outMap,
                              uint64_t* outMemSize = nullptr)
{
    const uint64_t allocSize = bytes ? bytes : 256u;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = allocSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (d->hasBda) bci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t allocatedBytes = 0;
    VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &buf);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetBufferMemoryRequirements(d->dev, buf, &mr);
        VkMemoryPropertyFlags props = hostVisible
            ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
               (readback ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0u))
            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        VkMemoryAllocateFlagsInfo flagsInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
        flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        if (d->hasBda) mai.pNext = &flagsInfo;
        mai.allocationSize = (mr.size >= EPI_VK12_TILE_BYTES) ? EpiVk12AlignUp(mr.size, EPI_VK12_TILE_BYTES) : mr.size;
        allocatedBytes = mai.allocationSize;
        mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, props);
        vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &mem);
        if (vr == VK_SUCCESS) vr = d->vk.BindBufferMemory(d->dev, buf, mem, 0);
    }
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateVkBufferFor %llu bytes host=%d -> %d", (unsigned long long)allocSize, (int)hostVisible, (int)vr);
        if (buf) d->vk.DestroyBuffer(d->dev, buf, nullptr);
        if (mem) d->vk.FreeMemory(d->dev, mem, nullptr);
        return false;
    }

    uint64_t va = 0;
    if (d->hasBda && d->vk.GetBufferDeviceAddress) {
        VkBufferDeviceAddressInfo bdai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
        bdai.buffer = buf;
        va = d->vk.GetBufferDeviceAddress(d->dev, &bdai);
    }
    if (!va) va = AllocSyntheticVa(d, allocSize);

    uint8_t* mapped = nullptr;
    if (hostVisible && outMap) {
        void* p = nullptr;
        if (d->vk.MapMemory(d->dev, mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS) mapped = static_cast<uint8_t*>(p);
    }

    RegisterBufferVa(d, va, allocSize, buf);
    *outBuf = buf;
    *outMem = mem;
    if (outGpuVa) *outGpuVa = va;
    if (outMap) *outMap = mapped;
    if (outMemSize) *outMemSize = allocatedBytes;
    return true;
}

static bool CreateSparseVkBufferFor(EpiVk12Device* d, EpiVk12Resource* r)
{
    if (!d->hasSparseBinding || !d->hasSparseResidencyBuffer) return false;
    const uint64_t alignedSize = EpiVk12AlignUp(r->desc.Width ? r->desc.Width : 1ULL, EPI_VK12_TILE_BYTES);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT |
                VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT |
                (d->hasSparseResidencyAliased ? VK_BUFFER_CREATE_SPARSE_ALIASED_BIT : 0u);
    bci.size = alignedSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (d->hasBda) bci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &r->buf);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateSparseVkBufferFor %llu bytes -> %d", (unsigned long long)alignedSize, (int)vr);
        return false;
    }

    uint64_t va = 0;
    if (d->hasBda && d->vk.GetBufferDeviceAddress) {
        VkBufferDeviceAddressInfo bdai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
        bdai.buffer = r->buf;
        va = d->vk.GetBufferDeviceAddress(d->dev, &bdai);
    }
    if (!va) va = AllocSyntheticVa(d, alignedSize);

    RegisterBufferVa(d, va, alignedSize, r->buf);
    r->gpuVa = va;
    r->ownsVkMem = false;
    r->isReserved = true;
    r->totalBytes = alignedSize;
    r->tiledLayout = EpiVk12BuildTiledBufferLayout(alignedSize);
    r->tileMappings.assign(r->tiledLayout.totalTiles, EpiVk12TileBinding{});
    EpiVk12LogVerbose("CreateSparseVkBuffer S_OK bytes=0x%llX tiles=%u va=0x%llX",
                      (unsigned long long)alignedSize, r->tiledLayout.totalTiles, (unsigned long long)va);
    return true;
}

static uint32_t FillTypelessSparseFormatList(DXGI_FORMAT fmt, VkFormat outFmts[6])
{
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        outFmts[0] = VK_FORMAT_R8G8B8A8_UNORM;
        outFmts[1] = VK_FORMAT_R8G8B8A8_SRGB;
        outFmts[2] = VK_FORMAT_R8G8B8A8_UINT;
        outFmts[3] = VK_FORMAT_R8G8B8A8_SNORM;
        outFmts[4] = VK_FORMAT_R8G8B8A8_SINT;
        return 5u;
    case DXGI_FORMAT_R32_TYPELESS:
        outFmts[0] = VK_FORMAT_R32_SFLOAT;
        outFmts[1] = VK_FORMAT_R32_UINT;
        outFmts[2] = VK_FORMAT_R32_SINT;
        return 3u;
    case DXGI_FORMAT_R32G32_TYPELESS:
        outFmts[0] = VK_FORMAT_R32G32_SFLOAT;
        outFmts[1] = VK_FORMAT_R32G32_UINT;
        outFmts[2] = VK_FORMAT_R32G32_SINT;
        return 3u;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        outFmts[0] = VK_FORMAT_R32G32B32A32_SFLOAT;
        outFmts[1] = VK_FORMAT_R32G32B32A32_UINT;
        outFmts[2] = VK_FORMAT_R32G32B32A32_SINT;
        return 3u;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        outFmts[0] = VK_FORMAT_R16G16B16A16_SFLOAT;
        outFmts[1] = VK_FORMAT_R16G16B16A16_UNORM;
        outFmts[2] = VK_FORMAT_R16G16B16A16_UINT;
        outFmts[3] = VK_FORMAT_R16G16B16A16_SNORM;
        outFmts[4] = VK_FORMAT_R16G16B16A16_SINT;
        return 5u;
    case DXGI_FORMAT_R16G16_TYPELESS:
        outFmts[0] = VK_FORMAT_R16G16_SFLOAT;
        outFmts[1] = VK_FORMAT_R16G16_UNORM;
        outFmts[2] = VK_FORMAT_R16G16_UINT;
        outFmts[3] = VK_FORMAT_R16G16_SNORM;
        outFmts[4] = VK_FORMAT_R16G16_SINT;
        return 5u;
    case DXGI_FORMAT_R16_TYPELESS:
        outFmts[0] = VK_FORMAT_R16_SFLOAT;
        outFmts[1] = VK_FORMAT_R16_UNORM;
        outFmts[2] = VK_FORMAT_R16_UINT;
        outFmts[3] = VK_FORMAT_R16_SNORM;
        outFmts[4] = VK_FORMAT_R16_SINT;
        return 5u;
    case DXGI_FORMAT_R8_TYPELESS:
        outFmts[0] = VK_FORMAT_R8_UNORM;
        outFmts[1] = VK_FORMAT_R8_UINT;
        outFmts[2] = VK_FORMAT_R8_SNORM;
        outFmts[3] = VK_FORMAT_R8_SINT;
        return 4u;
    case DXGI_FORMAT_R8G8_TYPELESS:
        outFmts[0] = VK_FORMAT_R8G8_UNORM;
        outFmts[1] = VK_FORMAT_R8G8_UINT;
        outFmts[2] = VK_FORMAT_R8G8_SNORM;
        outFmts[3] = VK_FORMAT_R8G8_SINT;
        return 4u;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        outFmts[0] = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        outFmts[1] = VK_FORMAT_A2B10G10R10_UINT_PACK32;
        return 2u;
    case DXGI_FORMAT_BC1_TYPELESS:
        outFmts[0] = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        outFmts[1] = VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC2_TYPELESS:
        outFmts[0] = VK_FORMAT_BC2_UNORM_BLOCK;
        outFmts[1] = VK_FORMAT_BC2_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC3_TYPELESS:
        outFmts[0] = VK_FORMAT_BC3_UNORM_BLOCK;
        outFmts[1] = VK_FORMAT_BC3_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC7_TYPELESS:
        outFmts[0] = VK_FORMAT_BC7_UNORM_BLOCK;
        outFmts[1] = VK_FORMAT_BC7_SRGB_BLOCK;
        return 2u;
    default:
        return 0u;
    }
}

static bool CreateSparseVkImageFor(EpiVk12Device* d, EpiVk12Resource* r)
{
    if (!d->hasSparseBinding || !d->hasSparseResidencyImage2D || r->fmtInfo.vkFmt == 0u) {
        return false;
    }
    // Tier 2 tiled textures are 2D / 2D-Array / Cube (not 3D; 3D requires Tier 3).
    if (r->desc.ResourceType == D3D12DDI_RT_TEXTURE3D) {
        EpiVk12Log("CreateSparseVkImageFor: 3D tiled texture requires TiledResourcesTier 3");
        return false;
    }

    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                (d->hasSparseResidencyAliased ? VK_IMAGE_CREATE_SPARSE_ALIASED_BIT : 0u);

    // IMPORTANT for Turnip a6xx: NEVER set VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT without an explicit
    // non-swapped VkImageFormatListCreateInfo, otherwise Turnip falls back to linear tiling which
    // conflicts with SPARSE_RESIDENCY_BIT. Non-typeless sparse images do not need MUTABLE_FORMAT_BIT.
    VkFormat fmtListArr[6] = {};
    VkImageFormatListCreateInfo fmtListCi = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
    if (r->fmtInfo.isTypeless) {
        const uint32_t cnt = FillTypelessSparseFormatList(r->desc.Format, fmtListArr);
        if (cnt > 0u) {
            fmtListCi.viewFormatCount = cnt;
            fmtListCi.pViewFormats = fmtListArr;
            ici.pNext = &fmtListCi;
            ici.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        }
    }

    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = (VkFormat)r->fmtInfo.vkFmt;
    ici.extent.width = (uint32_t)(r->desc.Width ? r->desc.Width : 1u);
    ici.extent.height = r->desc.Height ? r->desc.Height : 1u;
    ici.extent.depth = 1u;
    ici.mipLevels = r->desc.MipLevels ? r->desc.MipLevels : 1u;
    ici.arrayLayers = (uint32_t)(r->desc.DepthOrArraySize ? r->desc.DepthOrArraySize : 1u);
    ici.samples = (VkSampleCountFlagBits)(r->desc.SampleDesc.Count ? r->desc.SampleDesc.Count : 1u);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (r->fmtInfo.isDepth || r->fmtInfo.isStencil || (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) {
        ici.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else if (r->fmtInfo.blockW == 1u) {
        if (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) {
            ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) {
            ici.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        }
    }
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    const VkResult vr = d->vk.CreateImage(d->dev, &ici, nullptr, &r->img);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateSparseVkImageFor %ux%u mips=%u layers=%u fmt=%u(vk=%u) -> %d",
                   ici.extent.width, ici.extent.height, ici.mipLevels, ici.arrayLayers,
                   (UINT)r->desc.Format, r->fmtInfo.vkFmt, (int)vr);
        return false;
    }

    EpiVk12TileShape gran = {};
    bool haveGran = false;
    uint32_t vkMipTailFirstLod = 0xFFFFFFFFu;
    uint64_t vkMipTailOffset = 0u, vkMipTailSize = 0u, vkMipTailStride = 0u;
    bool vkMipTailSingle = false;

    if (d->vk.GetImageSparseMemoryRequirements) {
        uint32_t reqCount = 0;
        d->vk.GetImageSparseMemoryRequirements(d->dev, r->img, &reqCount, nullptr);
        if (reqCount > 0u) {
            std::vector<VkSparseImageMemoryRequirements> reqs(reqCount);
            d->vk.GetImageSparseMemoryRequirements(d->dev, r->img, &reqCount, reqs.data());
            const auto& req = reqs[0];
            if (req.formatProperties.imageGranularity.width > 0u &&
                req.formatProperties.imageGranularity.height > 0u) {
                gran = {
                    req.formatProperties.imageGranularity.width,
                    req.formatProperties.imageGranularity.height,
                    req.formatProperties.imageGranularity.depth ? req.formatProperties.imageGranularity.depth : 1u
                };
                haveGran = true;
            }
            vkMipTailFirstLod = req.imageMipTailFirstLod;
            vkMipTailOffset = req.imageMipTailOffset;
            vkMipTailSize = req.imageMipTailSize;
            vkMipTailStride = req.imageMipTailStride;
            vkMipTailSingle = (req.formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;
        }
    }

    r->tiledLayout = EpiVk12BuildTiledTexture2DLayout(
        ici.extent.width, ici.extent.height, ici.mipLevels, ici.arrayLayers,
        (uint32_t)r->desc.Format, (uint32_t)ici.samples,
        haveGran ? &gran : nullptr,
        vkMipTailFirstLod, vkMipTailOffset, vkMipTailSize, vkMipTailStride, vkMipTailSingle);
    r->tileMappings.assign(r->tiledLayout.totalTiles, EpiVk12TileBinding{});
    r->ownsVkMem = false;
    r->isReserved = true;
    r->totalBytes = r->tiledLayout.totalBytes;
    r->gpuVa = AllocSyntheticVa(d, r->totalBytes);

    EpiVk12LogVerbose("CreateSparseVkImage S_OK %ux%u mips=%u layers=%u fmt=%u tile=%ux%u stdMips=%u packedMips=%u packedTiles=%u totalTiles=%u",
                      ici.extent.width, ici.extent.height, ici.mipLevels, ici.arrayLayers, (UINT)r->desc.Format,
                      r->tiledLayout.tileShape.widthInTexels, r->tiledLayout.tileShape.heightInTexels,
                      r->tiledLayout.numStandardMips, r->tiledLayout.numPackedMips,
                      r->tiledLayout.numTilesForPackedMips, r->tiledLayout.totalTiles);
    return true;
}

static void InitFallbackDummyResources(EpiVk12Device* d)
{
    if (!d || d->dummyBuf) return;
    if (!CreateVkBufferFor(d, 4096u, true, false, &d->dummyBuf, &d->dummyBufMem, nullptr, nullptr)) return;
    if (d->vk.CreateBufferView) {
        VkBufferViewCreateInfo bvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
        bvci.buffer = d->dummyBuf;
        bvci.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        bvci.offset = 0;
        bvci.range = 4096u;
        (void)d->vk.CreateBufferView(d->dev, &bvci, nullptr, &d->dummyBufView);
    }
    if (d->vk.CreateSampler) {
        VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sci.magFilter = VK_FILTER_NEAREST;
        sci.minFilter = VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        (void)d->vk.CreateSampler(d->dev, &sci, nullptr, &d->dummySampler);
    }
}

static void DestroyFallbackDummyResources(EpiVk12Device* d)
{
    if (!d || !d->dev) return;
    if (d->dummySampler) { d->vk.DestroySampler(d->dev, d->dummySampler, nullptr); d->dummySampler = VK_NULL_HANDLE; }
    if (d->dummyBufView) { d->vk.DestroyBufferView(d->dev, d->dummyBufView, nullptr); d->dummyBufView = VK_NULL_HANDLE; }
    if (d->dummyBuf) {
        UnregisterBufferVa(d, d->dummyBuf);
        d->vk.DestroyBuffer(d->dev, d->dummyBuf, nullptr);
        d->dummyBuf = VK_NULL_HANDLE;
    }
    if (d->dummyBufMem) { d->vk.FreeMemory(d->dev, d->dummyBufMem, nullptr); d->dummyBufMem = VK_NULL_HANDLE; }
}

static bool CreateVkImageFor(EpiVk12Device* d, EpiVk12Resource* r, bool forceColorAttachment = false)
{
    if (r->fmtInfo.vkFmt == 0u) {
        EpiVk12Log("Unsupported DXGI_FORMAT %u for texture %llux%u",
                   (UINT)r->desc.Format, (unsigned long long)r->desc.Width, r->desc.Height);
        return false;
    }
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    switch (r->desc.ResourceType) {
    case D3D12DDI_RT_TEXTURE1D: ici.imageType = VK_IMAGE_TYPE_1D; break;
    case D3D12DDI_RT_TEXTURE3D: ici.imageType = VK_IMAGE_TYPE_3D; break;
    default:                    ici.imageType = VK_IMAGE_TYPE_2D; break;
    }
    ici.format = (VkFormat)r->fmtInfo.vkFmt;
    ici.extent.width = (uint32_t)(r->desc.Width ? r->desc.Width : 1u);
    ici.extent.height = r->desc.Height ? r->desc.Height : 1u;
    ici.extent.depth = (r->desc.ResourceType == D3D12DDI_RT_TEXTURE3D)
                           ? (uint32_t)(r->desc.DepthOrArraySize ? r->desc.DepthOrArraySize : 1u)
                           : 1u;
    ici.mipLevels = r->desc.MipLevels ? r->desc.MipLevels : 1u;
    ici.arrayLayers = (r->desc.ResourceType == D3D12DDI_RT_TEXTURE3D)
                          ? 1u
                          : (uint32_t)(r->desc.DepthOrArraySize ? r->desc.DepthOrArraySize : 1u);
    ici.samples = (VkSampleCountFlagBits)(r->desc.SampleDesc.Count ? r->desc.SampleDesc.Count : 1u);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (r->fmtInfo.isDepth || r->fmtInfo.isStencil || (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) {
        ici.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else if (r->fmtInfo.blockW == 1u) {
        if (forceColorAttachment || (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) {
            ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (r->desc.Flags & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) ici.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        ici.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    }
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkResult vr = d->vk.CreateImage(d->dev, &ici, nullptr, &r->img);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetImageMemoryRequirements(d->dev, r->img, &mr);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->mem);
        if (vr == VK_SUCCESS) vr = d->vk.BindImageMemory(d->dev, r->img, r->mem, 0);
    }
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateVkImageFor %ux%ux%u fmt=%u(vk=%u) -> %d",
                   ici.extent.width, ici.extent.height, ici.extent.depth,
                   (UINT)r->desc.Format, r->fmtInfo.vkFmt, (int)vr);
        if (r->img) { d->vk.DestroyImage(d->dev, r->img, nullptr); r->img = VK_NULL_HANDLE; }
        if (r->mem) { d->vk.FreeMemory(d->dev, r->mem, nullptr); r->mem = VK_NULL_HANDLE; }
        return false;
    }
    r->ownsVkMem = true;
    r->gpuVa = AllocSyntheticVa(d, r->totalBytes);
    return true;
}

// ---- Heap & Resource DDI ----

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY Vk12CalcPrivateHeapAndResourceSizes(
    D3D12DDI_HDEVICE,
    const D3D12DDIARG_CREATEHEAP_0001* pCreateHeap,
    const D3D12DDIARG_CREATERESOURCE_0003* pCreateResource)
{
    D3D12DDI_HEAP_AND_RESOURCE_SIZES s = {};
    if (pCreateHeap) s.Heap = sizeof(EpiVk12Heap);
    if (pCreateResource) s.Resource = sizeof(EpiVk12Resource);
    return s;
}

static HRESULT APIENTRY Vk12CreateHeapAndResource(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATEHEAP_0001* pCreateHeap,
    D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTResource,
    const D3D12DDIARG_CREATERESOURCE_0003* pCreateResource,
    const D3D12DDI_CLEAR_VALUES*,
    D3D12DDI_HRESOURCE hResource)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || d->deviceLost) return DXGI_ERROR_DEVICE_REMOVED;

    EpiVk12Heap* heap = nullptr;
    if (pCreateHeap && hHeap.pDrvPrivate) {
        heap = new (hHeap.pDrvPrivate) EpiVk12Heap();
        heap->desc = *pCreateHeap;
        heap->isHostVisible =
            (pCreateHeap->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE) ||
            (pCreateHeap->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);

        // Standalone heap (no committed resource): back with a Vulkan buffer/memory block so placed buffers/maps & tile pools work.
        if (!pCreateResource) {
            const bool readback = pCreateHeap->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
            if (!CreateVkBufferFor(d, pCreateHeap->ByteSize, heap->isHostVisible, readback,
                                   &heap->linearBuf, &heap->mem, &heap->gpuVa,
                                   heap->isHostVisible ? &heap->cpuMap : nullptr,
                                   &heap->memSize)) {
                heap->~EpiVk12Heap();
                return E_OUTOFMEMORY;
            }
        }
    } else if (hHeap.pDrvPrivate) {
        heap = static_cast<EpiVk12Heap*>(hHeap.pDrvPrivate);
    }

    if (pCreateResource && hResource.pDrvPrivate) {
        auto* r = new (hResource.pDrvPrivate) EpiVk12Resource();
        r->hRt = hRTResource;
        r->heap = heap;
        r->desc = *pCreateResource;
        r->isBuffer = (pCreateResource->ResourceType == D3D12DDI_RT_BUFFER);
        r->fmtInfo = EpiVk12GetFormatInfo((uint32_t)pCreateResource->Format);
        const bool is3D = (pCreateResource->ResourceType == D3D12DDI_RT_TEXTURE3D);
        const bool isReserved = (!pCreateHeap && !hHeap.pDrvPrivate);
        r->alignment = (uint32_t)EPI_VK12_RESOURCE_ALIGN;
        r->totalBytes = EpiVk12CalcResourceTotalBytes(
            r->isBuffer, pCreateResource->Width, pCreateResource->Height,
            pCreateResource->DepthOrArraySize, pCreateResource->MipLevels,
            (uint32_t)pCreateResource->Format, is3D, r->alignment);

        if (isReserved) {
            const bool ok = r->isBuffer ? CreateSparseVkBufferFor(d, r) : CreateSparseVkImageFor(d, r);
            if (!ok) {
                r->~EpiVk12Resource();
                return d->hasTiledResourcesTier2 ? E_OUTOFMEMORY : E_NOTIMPL;
            }
            return S_OK;
        }

        const bool hostVis = heap ? heap->isHostVisible : false;
        const bool readback = heap && (heap->desc.CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
        const bool isPrimary = heap && ((heap->desc.Flags & D3D12DDI_HEAP_FLAG_PRIMARY) != 0);
        const bool isCross = (pCreateResource->Flags & D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0;
        const bool isSimul = (pCreateResource->Flags & D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS) != 0;

        if (r->isBuffer) {
            uint64_t bufMemSize = 0;
            if (!CreateVkBufferFor(d, pCreateResource->Width, hostVis, readback,
                                   &r->buf, &r->mem, &r->gpuVa,
                                   hostVis ? &r->cpuMap : nullptr, &bufMemSize)) {
                r->~EpiVk12Resource();
                return E_OUTOFMEMORY;
            }
            r->ownsVkMem = true;
            if (pCreateHeap && heap) {
                heap->linearBuf = r->buf;
                heap->mem = r->mem;
                heap->memSize = bufMemSize;
                heap->gpuVa = r->gpuVa;
                heap->cpuMap = r->cpuMap;
            }
        } else {
            if (!CreateVkImageFor(d, r, isPrimary)) {
                r->~EpiVk12Resource();
                return E_OUTOFMEMORY;
            }
            const bool isDisplayable2D = (pCreateResource->ResourceType == D3D12DDI_RT_TEXTURE2D) &&
                                         (pCreateResource->SampleDesc.Count <= 1u) &&
                                         (pCreateResource->MipLevels <= 1u) &&
                                         (pCreateResource->DepthOrArraySize <= 1u) &&
                                         (EpiVk12DdiFormat(pCreateResource->Format) != D3DDDIFMT_UNKNOWN);
            if (isPrimary || isCross || (isSimul && isDisplayable2D)) {
                EpiVk12LogVerbose("CreateHeapAndResource KMD-surface %llux%u fmt=%u heapFlags=0x%X resFlags=0x%X",
                                  (unsigned long long)pCreateResource->Width, pCreateResource->Height,
                                  (UINT)pCreateResource->Format, heap ? (UINT)heap->desc.Flags : 0u,
                                  (UINT)pCreateResource->Flags);
                if (!CreateKmdSurfaceAlloc(d, r, isPrimary, /*isShared=*/true) && isPrimary) {
                    EpiVk12Log("CreateHeapAndResource: primary KMD alloc failed");
                    if (r->img) { d->vk.DestroyImage(d->dev, r->img, nullptr); r->img = VK_NULL_HANDLE; }
                    if (r->mem) { d->vk.FreeMemory(d->dev, r->mem, nullptr); r->mem = VK_NULL_HANDLE; }
                    r->~EpiVk12Resource();
                    return E_OUTOFMEMORY;
                }
                if (pCreateHeap && heap) {
                    heap->isKmdBacked = (r->hAlloc != 0);
                    heap->hAlloc = r->hAlloc;
                    heap->kmdGpuVa = r->kmdGpuVa;
                    heap->kmdMap = r->kmdMap;
                }
            }
        }
    }

    return S_OK;
}

static void APIENTRY Vk12DestroyHeapAndResource(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hHeap, D3D12DDI_HRESOURCE hResource)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d) return;

    EpiVk12Resource* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    EpiVk12Heap* heap = static_cast<EpiVk12Heap*>(hHeap.pDrvPrivate);

    if (r) {
        if (r->hAlloc) {
            bool gpuIdle = !d->deviceLost;
            if (gpuIdle && d->vk.DeviceWaitIdle) {
                const VkResult wvr = d->vk.DeviceWaitIdle(d->dev);
                if (wvr != VK_SUCCESS) {
                    if (wvr == VK_ERROR_DEVICE_LOST) d->deviceLost = true;
                    gpuIdle = false;
                }
            }
            AcquireSRWLockExclusive(&d->devLock);
            for (auto it = d->kmdResources.begin(); it != d->kmdResources.end(); ++it) {
                if (*it == r) { d->kmdResources.erase(it); break; }
            }
            ReleaseSRWLockExclusive(&d->devLock);

            if (r->kmdBuf) d->vk.DestroyBuffer(d->dev, r->kmdBuf, nullptr);
            if (r->kmdMem) d->vk.FreeMemory(d->dev, r->kmdMem, nullptr);
            if (r->kmdMap && d->kt->pfnUnlock2Cb) {
                D3DDDICB_UNLOCK2 u = { r->hAlloc };
                (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &u);
            }
            // Release outer KMD allocation / residency only after confirming the GPU is idle.
            // Mapped GPUVAs (MapGpuVirtualAddress) are unmapped automatically by Evict/Deallocate,
            // so do NOT call FreeGpuVirtualAddress (which is for ReserveGpuVirtualAddress ranges).
            if (gpuIdle) {
                if (!r->kmdOpened && d->um22 && d->um22->pfnDeallocateCb) {
                    D3D12DDICB_DEALLOCATE_0022 de = {};
                    de.hResource = r->hRt.handle;
                    de.NumAllocations = 1;
                    de.HandleList = &r->hAlloc;
                    (void)d->um22->pfnDeallocateCb(d->hRtDevice, &de);
                } else if (r->kmdOpened && d->kt && d->kt->pfnEvictCb) {
                    D3DDDICB_EVICT ev = {};
                    ev.NumAllocations = 1;
                    ev.AllocationList = &r->hAlloc;
                    (void)d->kt->pfnEvictCb(d->hRtDevice.handle, &ev);
                }
            }
        }
        if (r->cpuMap && r->mem && r->ownsVkMem) d->vk.UnmapMemory(d->dev, r->mem);
        if (r->buf) {
            UnregisterBufferVa(d, r->buf);
            if (heap && heap->linearBuf == r->buf) heap->linearBuf = VK_NULL_HANDLE;
            d->vk.DestroyBuffer(d->dev, r->buf, nullptr);
        }
        if (r->img) d->vk.DestroyImage(d->dev, r->img, nullptr);
        if (r->mem && r->ownsVkMem) {
            if (heap && heap->mem == r->mem) { heap->mem = VK_NULL_HANDLE; heap->linearBuf = VK_NULL_HANDLE; heap->cpuMap = nullptr; }
            d->vk.FreeMemory(d->dev, r->mem, nullptr);
        }
        r->~EpiVk12Resource();
    }

    if (heap) {
        if (heap->cpuMap && heap->mem) d->vk.UnmapMemory(d->dev, heap->mem);
        if (heap->linearBuf) {
            UnregisterBufferVa(d, heap->linearBuf);
            d->vk.DestroyBuffer(d->dev, heap->linearBuf, nullptr);
        }
        if (heap->mem) d->vk.FreeMemory(d->dev, heap->mem, nullptr);
        heap->~EpiVk12Heap();
    }
}

static HRESULT APIENTRY Vk12MapHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HHEAP hHeap, VOID** ppData)
{
    EpiVk12Device* d = Dev(hDev);
    auto* heap = static_cast<EpiVk12Heap*>(hHeap.pDrvPrivate);
    if (!d || !heap || !ppData) return E_INVALIDARG;
    if (heap->cpuMap) {
        ++heap->mapCount;
        *ppData = heap->cpuMap;
        return S_OK;
    }
    if (heap->kmdMap) {
        ++heap->mapCount;
        *ppData = heap->kmdMap;
        return S_OK;
    }
    if (heap->mem) {
        void* p = nullptr;
        const VkResult vr = d->vk.MapMemory(d->dev, heap->mem, 0, VK_WHOLE_SIZE, 0, &p);
        if (vr == VK_SUCCESS && p) {
            heap->cpuMap = static_cast<uint8_t*>(p);
            ++heap->mapCount;
            *ppData = p;
            return S_OK;
        }
    }
    return E_FAIL;
}

static void APIENTRY Vk12UnmapHeap(D3D12DDI_HDEVICE, D3D12DDI_HHEAP hHeap)
{
    auto* heap = static_cast<EpiVk12Heap*>(hHeap.pDrvPrivate);
    if (heap && heap->mapCount > 0) --heap->mapCount;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY Vk12CalcPrivateOpenedHeapAndResourceSizes(
    D3D12DDI_HDEVICE, const D3D12DDIARG_OPENHEAP_0003*)
{
    return { sizeof(EpiVk12Heap), sizeof(EpiVk12Resource) };
}

static HRESULT APIENTRY Vk12OpenHeapAndResource(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_OPENHEAP_0003* pOpen,
    D3D12DDI_HHEAP hHeap,
    D3D12DDI_HRTRESOURCE hRTResource,
    D3D12DDI_HRESOURCE hResource)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !pOpen) return E_INVALIDARG;

    EpiVk12Heap* heap = hHeap.pDrvPrivate ? new (hHeap.pDrvPrivate) EpiVk12Heap() : nullptr;
    EpiVk12Resource* r = hResource.pDrvPrivate ? new (hResource.pDrvPrivate) EpiVk12Resource() : nullptr;
    if (r) {
        r->hRt = hRTResource;
        r->heap = heap;
        r->hKMResource = pOpen->hKMResource.handle;
        r->kmdOpened = true;
        if (pOpen->NumAllocations > 0 && pOpen->pOpenAllocationInfo) {
            r->hAlloc = pOpen->pOpenAllocationInfo[0].hAllocation;
            const auto* ad = (pOpen->pOpenAllocationInfo[0].PrivateDriverDataSize >= sizeof(EPI_VK12_ALLOC_DESC) &&
                              pOpen->pOpenAllocationInfo[0].pPrivateDriverData)
                                 ? static_cast<const EPI_VK12_ALLOC_DESC*>(pOpen->pOpenAllocationInfo[0].pPrivateDriverData)
                                 : nullptr;
            if (ad && ad->Magic != EPI_VK12_ALLOC_MAGIC) ad = nullptr;
            const auto* rd = (pOpen->PrivateDriverDataSize >= sizeof(EPI_VK12_WARP_RES_DESC) &&
                              pOpen->pPrivateDriverData)
                                 ? static_cast<const EPI_VK12_WARP_RES_DESC*>(pOpen->pPrivateDriverData)
                                 : nullptr;
            if (rd && rd->Magic != EPI_VK12_WARP_MAGIC) rd = nullptr;

            if (ad || rd) {
                r->desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
                r->desc.Width = rd ? (rd->Blob.Width ? rd->Blob.Width : 1u) : (ad->Width ? ad->Width : 1u);
                r->desc.Height = rd ? (rd->Blob.Height ? rd->Blob.Height : 1u) : (ad->Height ? ad->Height : 1u);
                r->desc.DepthOrArraySize = 1;
                r->desc.MipLevels = 1;
                if (rd) {
                    r->desc.Format = static_cast<DXGI_FORMAT>(rd->Blob.Format);
                    r->kmdPitch = rd->Blob.Pitch;
                } else {
                    switch (ad->Format) {
                    case D3DDDIFMT_X8R8G8B8:     r->desc.Format = DXGI_FORMAT_B8G8R8X8_UNORM; break;
                    case D3DDDIFMT_A8B8G8R8:     r->desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
                    case D3DDDIFMT_A2B10G10R10:  r->desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM; break;
                    case D3DDDIFMT_A16B16G16R16F:r->desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
                    default:                     r->desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
                    }
                    r->kmdPitch = ad->Pitch;
                }
                r->desc.SampleDesc = { 1, 0 };
                r->desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
                r->fmtInfo = EpiVk12GetFormatInfo((uint32_t)r->desc.Format);
                r->kmdCached = ad && ((ad->Flags & EPI_VK12_ALLOC_CACHED) != 0);
                const uint64_t allocBytes = ad ? (((uint64_t)ad->SizeBytes + 0xFFFu) & ~0xFFFULL)
                                               : (((uint64_t)rd->Blob.Bytes + 0xFFFu) & ~0xFFFULL);
                const bool hasTrailer = ad && ((ad->Flags & EPI_VK12_ALLOC_TRAILER) != 0) &&
                                        allocBytes > EPI_SURFACE_TRAILER_BYTES;
                const bool cpuVisible = ad && ((ad->Flags & EPI_VK12_ALLOC_CPUVIS) != 0);
                r->kmdAllocBytes = (ULONG)allocBytes;
                r->kmdBytes = (ULONG)(allocBytes - (hasTrailer ? EPI_SURFACE_TRAILER_BYTES : 0u));
                r->isShared = true;
                const uint64_t rowBytes = ((r->desc.Width + r->fmtInfo.blockW - 1u) / r->fmtInfo.blockW) * r->fmtInfo.blockBytes;
                const uint64_t rows = ((uint64_t)r->desc.Height + r->fmtInfo.blockH - 1u) / r->fmtInfo.blockH;
                const uint64_t needBytes = (uint64_t)r->kmdPitch * rows;
                if (r->desc.Width == 0 || r->desc.Height == 0 || r->desc.Width > 16384 || r->desc.Height > 16384 ||
                    allocBytes == 0 || r->kmdPitch < rowBytes || needBytes == 0 || needBytes > r->kmdBytes) {
                    EpiVk12Log("OpenHeapAndResource invalid bounds %llux%u fmt=%u pitch=%u req=0x%llX alloc=0x%X",
                               (unsigned long long)r->desc.Width, r->desc.Height, (UINT)r->desc.Format,
                               r->kmdPitch, (unsigned long long)needBytes, r->kmdBytes);
                    r->hAlloc = 0;
                    r->~EpiVk12Resource();
                    if (heap) heap->~EpiVk12Heap();
                    return E_INVALIDARG;
                }
                (void)CreateVkImageFor(d, r, true);
                (void)AttachKmdSurface(d, r, allocBytes, hasTrailer, cpuVisible);
            }
        }
    }
    return S_OK;
}

static void APIENTRY Vk12CheckResourceAllocationInfo(
    D3D12DDI_HDEVICE,
    const D3D12DDIARG_CREATERESOURCE_0003* pDesc,
    D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS,
    UINT32 alignmentRestriction,
    UINT,
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* pInfo)
{
    if (!pInfo) return;
    memset(pInfo, 0, sizeof(*pInfo));
    if (!pDesc) return;
    const bool isBuffer = (pDesc->ResourceType == D3D12DDI_RT_BUFFER);
    const bool is3D = (pDesc->ResourceType == D3D12DDI_RT_TEXTURE3D);
    const uint32_t align = alignmentRestriction ? alignmentRestriction : (uint32_t)EPI_VK12_RESOURCE_ALIGN;
    pInfo->ResourceDataAlignment = align;
    if (!isBuffer && !is3D && pDesc->Layout == D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE) {
        const auto tl = EpiVk12BuildTiledTexture2DLayout(
            (uint32_t)(pDesc->Width ? pDesc->Width : 1u),
            pDesc->Height ? pDesc->Height : 1u,
            pDesc->MipLevels ? pDesc->MipLevels : 1u,
            pDesc->DepthOrArraySize ? pDesc->DepthOrArraySize : 1u,
            (uint32_t)pDesc->Format,
            pDesc->SampleDesc.Count ? pDesc->SampleDesc.Count : 1u);
        pInfo->ResourceDataSize = tl.totalBytes ? tl.totalBytes : EPI_VK12_TILE_BYTES;
    } else {
        pInfo->ResourceDataSize = EpiVk12CalcResourceTotalBytes(
            isBuffer, pDesc->Width, pDesc->Height, pDesc->DepthOrArraySize, pDesc->MipLevels,
            (uint32_t)pDesc->Format, is3D, align);
    }
    pInfo->Layout = isBuffer ? D3D12DDI_TL_ROW_MAJOR : pDesc->Layout;
}

static void APIENTRY Vk12CheckExistingResourceAllocationInfo(
    D3D12DDI_HDEVICE,
    D3D12DDI_HRESOURCE hResource,
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* pInfo)
{
    if (!pInfo) return;
    memset(pInfo, 0, sizeof(*pInfo));
    auto* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    if (!r) return;
    pInfo->ResourceDataSize = r->totalBytes;
    pInfo->ResourceDataAlignment = r->alignment;
    pInfo->Layout = r->isBuffer ? D3D12DDI_TL_ROW_MAJOR : r->desc.Layout;
}

static void APIENTRY Vk12CheckSubresourceInfo(
    D3D12DDI_HDEVICE,
    D3D12DDI_HRESOURCE hResource,
    UINT subresource,
    D3D12DDI_SUBRESOURCE_INFO* pInfo)
{
    if (!pInfo) return;
    memset(pInfo, 0, sizeof(*pInfo));
    auto* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    if (!r) return;
    if (r->isBuffer) {
        pInfo->Offset = 0;
        pInfo->RowStride = r->desc.Width;
        pInfo->DepthStride = r->desc.Width;
        return;
    }
    const bool is3D = (r->desc.ResourceType == D3D12DDI_RT_TEXTURE3D);
    const EpiVk12SubresourceLayout l = EpiVk12CalcSubresourceLayout(
        (uint32_t)r->desc.Width, r->desc.Height,
        is3D ? r->desc.DepthOrArraySize : 1u,
        r->desc.MipLevels,
        is3D ? 1u : r->desc.DepthOrArraySize,
        (uint32_t)r->desc.Format, is3D, subresource);
    pInfo->Offset = l.offset;
    pInfo->RowStride = l.rowStride;
    pInfo->DepthStride = l.depthStride;
}

static D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY Vk12CheckResourceVirtualAddress(
    D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE hResource)
{
    auto* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    return r ? r->gpuVa : 0u;
}

static D3DKMT_HANDLE APIENTRY Vk12CheckResourceAllocationHandle(
    D3D12DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hResource)
{
    EpiVk12Device* d = Dev(hDev);
    auto* r = static_cast<EpiVk12Resource*>(hResource.pDrvPrivate);
    if (!r) return 0u;
    if (!r->hAlloc && d && !r->isBuffer && r->img && r->hRt.handle &&
        EpiVk12DdiFormat(r->desc.Format) != D3DDDIFMT_UNKNOWN) {
        EpiVk12LogVerbose("CheckResourceAllocationHandle: lazy KMD surface alloc %llux%u fmt=%u",
                          (unsigned long long)r->desc.Width, r->desc.Height, (UINT)r->desc.Format);
        if (CreateKmdSurfaceAlloc(d, r, false, true)) {
            r->imgDirtyToKmd = true;
        }
    }
    return r->hAlloc;
}

static HRESULT APIENTRY Vk12MakeResident(D3D12DDI_HDEVICE, D3D12DDIARG_MAKERESIDENT_0001* p)
{
    if (p) {
        p->WaitMask = 0;
        for (UINT i = 0; i < p->NumAdapters && p->pPagingFenceValue; ++i) p->pPagingFenceValue[i] = 0;
    }
    return S_OK;
}

static HRESULT APIENTRY Vk12Evict(D3D12DDI_HDEVICE, const D3D12DDIARG_EVICT*) { return S_OK; }
static HRESULT APIENTRY Vk12OfferResources(D3D12DDI_HDEVICE, const D3D12DDIARG_OFFERRESOURCES*) { return S_OK; }

static HRESULT APIENTRY Vk12ReclaimResources(D3D12DDI_HDEVICE, D3D12DDIARG_RECLAIMRESOURCES_0001* p)
{
    if (p) {
        for (UINT i = 0; p->pDiscarded && i < p->NumObjects; ++i) p->pDiscarded[i] = FALSE;
        p->WaitMask = 0;
    }
    return S_OK;
}

// ---- Descriptor Heaps & Views ----

static SIZE_T APIENTRY Vk12CalcPrivateDescriptorHeapSize(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001*)
{
    return sizeof(EpiVk12DescriptorHeap);
}

static HRESULT APIENTRY Vk12CreateDescriptorHeap(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001* pDesc,
    D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || !pDesc || !hHeap.pDrvPrivate) return E_INVALIDARG;
    auto* dh = new (hHeap.pDrvPrivate) EpiVk12DescriptorHeap();
    dh->type = pDesc->Type;
    dh->flags = pDesc->Flags;
    dh->numDescriptors = pDesc->NumDescriptors ? pDesc->NumDescriptors : 1u;

    const SIZE_T bytes = (SIZE_T)dh->numDescriptors * sizeof(EpiVk12Descriptor);
    dh->slots = static_cast<EpiVk12Descriptor*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!dh->slots) {
        dh->~EpiVk12DescriptorHeap();
        return E_OUTOFMEMORY;
    }

    AcquireSRWLockExclusive(&d->devLock);
    dh->heapId = d->nextHeapId++;
    d->descHeaps[dh->heapId] = dh;
    ReleaseSRWLockExclusive(&d->devLock);
    return S_OK;
}

static void DestroyDescriptorSlot(EpiVk12Device* d, EpiVk12Descriptor& slot)
{
    if (d && (slot.descFlags & EPI_VK12_DESC_FLAG_OWNS_VK)) {
        if (slot.imgView) d->vk.DestroyImageView(d->dev, slot.imgView, nullptr);
        if (slot.kind == EpiVk12DescKind::Sampler && slot.sampler) {
            d->vk.DestroySampler(d->dev, slot.sampler, nullptr);
        } else if ((slot.descFlags & EPI_VK12_DESC_FLAG_TYPED_BUF) && slot.bufView) {
            d->vk.DestroyBufferView(d->dev, slot.bufView, nullptr);
        }
    }
    slot.imgView = VK_NULL_HANDLE;
    slot.sampler = VK_NULL_HANDLE;
    slot.kind = EpiVk12DescKind::Empty;
    slot.descFlags = 0;
    slot.res = nullptr;
    slot.gpuVa = 0;
    slot.byteSize = 0;
}

static void APIENTRY Vk12DestroyDescriptorHeap(D3D12DDI_HDEVICE hDev, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    EpiVk12Device* d = Dev(hDev);
    auto* dh = static_cast<EpiVk12DescriptorHeap*>(hHeap.pDrvPrivate);
    if (!dh) return;
    if (d) {
        AcquireSRWLockExclusive(&d->devLock);
        d->descHeaps.erase(dh->heapId);
        ReleaseSRWLockExclusive(&d->devLock);
        if (dh->slots) {
            for (uint32_t i = 0; i < dh->numDescriptors; ++i) DestroyDescriptorSlot(d, dh->slots[i]);
        }
    }
    if (dh->slots) { VirtualFree(dh->slots, 0, MEM_RELEASE); dh->slots = nullptr; }
    dh->~EpiVk12DescriptorHeap();
}

static UINT APIENTRY Vk12GetDescriptorSizeInBytes(D3D12DDI_HDEVICE, D3D12DDI_DESCRIPTOR_HEAP_TYPE)
{
    return EPI_VK12_DESCRIPTOR_STRIDE;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY Vk12GetCPUDescriptorHandleForHeapStart(
    D3D12DDI_HDEVICE, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    auto* dh = static_cast<EpiVk12DescriptorHeap*>(hHeap.pDrvPrivate);
    D3D12DDI_CPU_DESCRIPTOR_HANDLE h = {};
    if (dh && dh->slots) h.ptr = EpiVk12EncodeCpuHandle(reinterpret_cast<uintptr_t>(dh->slots), 0u);
    return h;
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY Vk12GetGPUDescriptorHandleForHeapStart(
    D3D12DDI_HDEVICE, D3D12DDI_HDESCRIPTORHEAP hHeap)
{
    auto* dh = static_cast<EpiVk12DescriptorHeap*>(hHeap.pDrvPrivate);
    D3D12DDI_GPU_DESCRIPTOR_HANDLE h = {};
    if (dh) h.ptr = EpiVk12EncodeGpuHandle(dh->heapId, 0u);
    return h;
}

static VkImageView CreateImageViewHelper(EpiVk12Device* d, EpiVk12Resource* r, DXGI_FORMAT fmt,
                                         VkImageViewType viewType, uint32_t baseMip, uint32_t mipCount,
                                         uint32_t baseLayer, uint32_t layerCount)
{
    if (!r || !r->img) return VK_NULL_HANDLE;
    const DXGI_FORMAT useFmt = (fmt == DXGI_FORMAT_UNKNOWN) ? r->desc.Format : fmt;
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)useFmt);
    if (fi.vkFmt == 0u) return VK_NULL_HANDLE;

    VkImageViewCreateInfo iv = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    iv.image = r->img;
    iv.viewType = viewType;
    iv.format = (VkFormat)fi.vkFmt;
    iv.subresourceRange.aspectMask = fi.aspect;
    iv.subresourceRange.baseMipLevel = baseMip;
    iv.subresourceRange.levelCount = mipCount ? mipCount : VK_REMAINING_MIP_LEVELS;
    iv.subresourceRange.baseArrayLayer = baseLayer;
    iv.subresourceRange.layerCount = layerCount ? layerCount : VK_REMAINING_ARRAY_LAYERS;

    VkImageView view = VK_NULL_HANDLE;
    if (d->vk.CreateImageView(d->dev, &iv, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    return view;
}

static void APIENTRY Vk12CreateRenderTargetView(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !pDesc || !slot) return;
    DestroyDescriptorSlot(d, *slot);

    auto* r = static_cast<EpiVk12Resource*>(pDesc->hDrvResource.pDrvPrivate);
    slot->kind = EpiVk12DescKind::Rtv;
    slot->dim = (uint8_t)pDesc->ResourceDimension;
    slot->format = (pDesc->Format == DXGI_FORMAT_UNKNOWN && r) ? r->desc.Format : pDesc->Format;
    slot->res = r;
    slot->sizeOrMip = 0;
    slot->firstLayer = 0;
    slot->layerCount = 1;
    slot->mipCount = 1;

    if (r && r->img) {
        VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
        if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            slot->sizeOrMip = pDesc->Tex2D.MipSlice;
            slot->firstLayer = pDesc->Tex2D.FirstArraySlice;
            slot->layerCount = pDesc->Tex2D.ArraySize ? pDesc->Tex2D.ArraySize : 1u;
            if (slot->layerCount > 1u) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE1D) {
            slot->sizeOrMip = pDesc->Tex1D.MipSlice;
            slot->firstLayer = pDesc->Tex1D.FirstArraySlice;
            slot->layerCount = pDesc->Tex1D.ArraySize ? pDesc->Tex1D.ArraySize : 1u;
            vt = slot->layerCount > 1u ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE3D) {
            slot->sizeOrMip = pDesc->Tex3D.MipSlice;
            slot->firstLayer = pDesc->Tex3D.FirstW;
            slot->layerCount = pDesc->Tex3D.WSize ? pDesc->Tex3D.WSize : 1u;
            vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        }
        slot->imgView = CreateImageViewHelper(d, r, slot->format, vt, slot->sizeOrMip, 1u, slot->firstLayer, slot->layerCount);
        if (slot->imgView) slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CreateDepthStencilView(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !pDesc || !slot) return;
    DestroyDescriptorSlot(d, *slot);

    auto* r = static_cast<EpiVk12Resource*>(pDesc->hDrvResource.pDrvPrivate);
    slot->kind = EpiVk12DescKind::Dsv;
    slot->dim = (uint8_t)pDesc->ResourceDimension;
    slot->flags = (uint8_t)pDesc->Flags;
    slot->format = (pDesc->Format == DXGI_FORMAT_UNKNOWN && r) ? r->desc.Format : pDesc->Format;
    slot->res = r;
    slot->sizeOrMip = pDesc->Tex2D.MipSlice;
    slot->firstLayer = pDesc->Tex2D.FirstArraySlice;
    slot->layerCount = pDesc->Tex2D.ArraySize ? pDesc->Tex2D.ArraySize : 1u;
    slot->mipCount = 1;

    if (r && r->img) {
        const VkImageViewType vt = (slot->layerCount > 1u) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        slot->imgView = CreateImageViewHelper(d, r, slot->format, vt, slot->sizeOrMip, 1u, slot->firstLayer, slot->layerCount);
        if (slot->imgView) slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CreateShaderResourceView(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !pDesc || !slot) return;
    DestroyDescriptorSlot(d, *slot);

    auto* r = static_cast<EpiVk12Resource*>(pDesc->hDrvResource.pDrvPrivate);
    slot->kind = EpiVk12DescKind::Srv;
    slot->dim = (uint8_t)pDesc->ResourceDimension;
    slot->format = (pDesc->Format == DXGI_FORMAT_UNKNOWN && r) ? r->desc.Format : pDesc->Format;
    slot->res = r;
    if (r && r->isBuffer) {
        const bool isRaw = (pDesc->Buffer.Flags & D3D12DDI_BUFFER_SRV_FLAG_RAW) != 0;
        const bool isStruct = (pDesc->Buffer.StructureByteStride != 0u);
        const EpiVk12FormatInfo bfi = EpiVk12GetFormatInfo((uint32_t)slot->format);
        const uint64_t elemStride = isStruct ? (uint64_t)pDesc->Buffer.StructureByteStride
                                  : isRaw    ? 4ULL
                                             : (bfi.blockBytes ? (uint64_t)bfi.blockBytes : 4ULL);
        const uint64_t byteOff = pDesc->Buffer.FirstElement * elemStride;
        const uint64_t byteLen = (uint64_t)pDesc->Buffer.NumElements * elemStride;
        slot->gpuVa = r->gpuVa + byteOff;
        slot->byteSize = byteLen ? byteLen : (r->desc.Width > byteOff ? r->desc.Width - byteOff : 4ULL);
        slot->sizeOrMip = pDesc->Buffer.NumElements;
        if (!isRaw && !isStruct && bfi.vkFmt != 0u && r->buf && d->vk.CreateBufferView) {
            VkBufferViewCreateInfo bvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
            bvci.buffer = r->buf;
            bvci.format = (VkFormat)bfi.vkFmt;
            bvci.offset = byteOff;
            bvci.range = slot->byteSize;
            if (d->vk.CreateBufferView(d->dev, &bvci, nullptr, &slot->bufView) == VK_SUCCESS) {
                slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK | EPI_VK12_DESC_FLAG_TYPED_BUF;
            }
        }
    } else if (r && r->img) {
        VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
        uint32_t bm = 0, mc = 1, bl = 0, lc = 1;
        if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE2D) {
            bm = pDesc->Tex2D.MostDetailedMip;
            mc = (pDesc->Tex2D.MipLevels == ~0u) ? (r->desc.MipLevels - bm) : pDesc->Tex2D.MipLevels;
            bl = pDesc->Tex2D.FirstArraySlice;
            lc = pDesc->Tex2D.ArraySize ? pDesc->Tex2D.ArraySize : 1u;
            if (lc > 1u) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE1D) {
            bm = pDesc->Tex1D.MostDetailedMip;
            mc = (pDesc->Tex1D.MipLevels == ~0u) ? (r->desc.MipLevels - bm) : pDesc->Tex1D.MipLevels;
            bl = pDesc->Tex1D.FirstArraySlice;
            lc = pDesc->Tex1D.ArraySize ? pDesc->Tex1D.ArraySize : 1u;
            vt = lc > 1u ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE3D) {
            bm = pDesc->Tex3D.MostDetailedMip;
            mc = (pDesc->Tex3D.MipLevels == ~0u) ? (r->desc.MipLevels - bm) : pDesc->Tex3D.MipLevels;
            vt = VK_IMAGE_VIEW_TYPE_3D;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURECUBE) {
            bm = pDesc->TexCube.MostDetailedMip;
            mc = (pDesc->TexCube.MipLevels == ~0u) ? (r->desc.MipLevels - bm) : pDesc->TexCube.MipLevels;
            bl = pDesc->TexCube.First2DArrayFace;
            lc = (pDesc->TexCube.NumCubes ? pDesc->TexCube.NumCubes : 1u) * 6u;
            vt = pDesc->TexCube.NumCubes > 1u ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
        }
        slot->sizeOrMip = bm;
        slot->mipCount = mc;
        slot->firstLayer = bl;
        slot->layerCount = lc;
        slot->imgView = CreateImageViewHelper(d, r, slot->format, vt, bm, mc, bl, lc);
        if (slot->imgView) slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CreateUnorderedAccessView(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !pDesc || !slot) return;
    DestroyDescriptorSlot(d, *slot);

    auto* r = static_cast<EpiVk12Resource*>(pDesc->hDrvResource.pDrvPrivate);
    slot->kind = EpiVk12DescKind::Uav;
    slot->dim = (uint8_t)pDesc->ResourceDimension;
    slot->format = (pDesc->Format == DXGI_FORMAT_UNKNOWN && r) ? r->desc.Format : pDesc->Format;
    slot->res = r;
    if (r && r->isBuffer) {
        const bool isRaw = (pDesc->Buffer.Flags & D3D12DDI_BUFFER_UAV_FLAG_RAW) != 0;
        const bool isStruct = (pDesc->Buffer.StructureByteStride != 0u);
        const EpiVk12FormatInfo bfi = EpiVk12GetFormatInfo((uint32_t)slot->format);
        const uint64_t elemStride = isStruct ? (uint64_t)pDesc->Buffer.StructureByteStride
                                  : isRaw    ? 4ULL
                                             : (bfi.blockBytes ? (uint64_t)bfi.blockBytes : 4ULL);
        const uint64_t byteOff = pDesc->Buffer.FirstElement * elemStride;
        const uint64_t byteLen = (uint64_t)pDesc->Buffer.NumElements * elemStride;
        slot->gpuVa = r->gpuVa + byteOff;
        slot->byteSize = byteLen ? byteLen : (r->desc.Width > byteOff ? r->desc.Width - byteOff : 4ULL);
        slot->sizeOrMip = pDesc->Buffer.NumElements;
        if (!isRaw && !isStruct && bfi.vkFmt != 0u && r->buf && d->vk.CreateBufferView) {
            VkBufferViewCreateInfo bvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
            bvci.buffer = r->buf;
            bvci.format = (VkFormat)bfi.vkFmt;
            bvci.offset = byteOff;
            bvci.range = slot->byteSize;
            if (d->vk.CreateBufferView(d->dev, &bvci, nullptr, &slot->bufView) == VK_SUCCESS) {
                slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK | EPI_VK12_DESC_FLAG_TYPED_BUF;
            }
        }
    } else if (r && r->img) {
        VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
        if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE1D) {
            slot->sizeOrMip = pDesc->Tex1D.MipSlice;
            slot->firstLayer = pDesc->Tex1D.FirstArraySlice;
            slot->layerCount = pDesc->Tex1D.ArraySize ? pDesc->Tex1D.ArraySize : 1u;
            vt = (slot->layerCount > 1u) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        } else if (pDesc->ResourceDimension == D3D12DDI_RD_TEXTURE3D) {
            slot->sizeOrMip = pDesc->Tex3D.MipSlice;
            slot->firstLayer = pDesc->Tex3D.FirstW;
            slot->layerCount = pDesc->Tex3D.WSize ? pDesc->Tex3D.WSize : 1u;
            vt = VK_IMAGE_VIEW_TYPE_3D;
        } else {
            slot->sizeOrMip = pDesc->Tex2D.MipSlice;
            slot->firstLayer = pDesc->Tex2D.FirstArraySlice;
            slot->layerCount = pDesc->Tex2D.ArraySize ? pDesc->Tex2D.ArraySize : 1u;
            vt = (slot->layerCount > 1u) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        }
        slot->imgView = CreateImageViewHelper(d, r, slot->format, vt, slot->sizeOrMip, 1u, slot->firstLayer, slot->layerCount);
        if (slot->imgView) slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CreateConstantBufferView(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !slot) return;
    DestroyDescriptorSlot(d, *slot);
    slot->kind = EpiVk12DescKind::Cbv;
    if (pDesc) {
        slot->gpuVa = pDesc->BufferLocation;
        slot->byteSize = pDesc->SizeInBytes;
        slot->sizeOrMip = pDesc->SizeInBytes;
    }
}

static VkCompareOp ConvertCompareFunc(uint32_t fn)
{
    switch (fn) {
    case D3D12DDI_COMPARISON_FUNC_NEVER:         return VK_COMPARE_OP_NEVER;
    case D3D12DDI_COMPARISON_FUNC_LESS:          return VK_COMPARE_OP_LESS;
    case D3D12DDI_COMPARISON_FUNC_EQUAL:         return VK_COMPARE_OP_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_LESS_EQUAL:    return VK_COMPARE_OP_LESS_OR_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_GREATER:       return VK_COMPARE_OP_GREATER;
    case D3D12DDI_COMPARISON_FUNC_NOT_EQUAL:     return VK_COMPARE_OP_NOT_EQUAL;
    case D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default:                                     return VK_COMPARE_OP_ALWAYS;
    }
}

static VkSamplerAddressMode ConvertAddressMode(D3D12DDI_TEXTURE_ADDRESS_MODE m)
{
    switch (m) {
    case D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR:     return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP:      return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER:     return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3D12DDI_TEXTURE_ADDRESS_MODE_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default:                                       return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

static VkBorderColor ConvertStaticBorderColor(uint32_t bc)
{
    switch (bc) {
    case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK:      return VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE:      return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT: return VK_BORDER_COLOR_INT_OPAQUE_BLACK;
    case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT: return VK_BORDER_COLOR_INT_OPAQUE_WHITE;
    default:                                             return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
}

static void APIENTRY Vk12CreateSampler(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_SAMPLER* pDesc,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    EpiVk12Device* d = Dev(hDev);
    auto* slot = reinterpret_cast<EpiVk12Descriptor*>(dest.ptr);
    if (!d || !pDesc || !pDesc->pSamplerDesc || !slot) return;
    DestroyDescriptorSlot(d, *slot);

    const D3D12DDI_SAMPLER_DESC& s = *pDesc->pSamplerDesc;
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.minFilter = (D3D12DDI_DECODE_MIN_FILTER(s.Filter) == D3D12DDI_FILTER_TYPE_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.magFilter = (D3D12DDI_DECODE_MAG_FILTER(s.Filter) == D3D12DDI_FILTER_TYPE_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = (D3D12DDI_DECODE_MIP_FILTER(s.Filter) == D3D12DDI_FILTER_TYPE_LINEAR) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ConvertAddressMode(s.AddressU);
    ci.addressModeV = ConvertAddressMode(s.AddressV);
    ci.addressModeW = ConvertAddressMode(s.AddressW);
    ci.mipLodBias = s.MipLODBias;
    ci.anisotropyEnable = (D3D12DDI_DECODE_IS_ANISOTROPIC_FILTER(s.Filter) && d->feats.samplerAnisotropy) ? VK_TRUE : VK_FALSE;
    ci.maxAnisotropy = (float)(s.MaxAnisotropy ? s.MaxAnisotropy : 1u);
    const auto reduction = D3D12DDI_DECODE_FILTER_REDUCTION(s.Filter);
    ci.compareEnable = (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_COMPARISON) ? VK_TRUE : VK_FALSE;
    ci.compareOp = ConvertCompareFunc((uint32_t)s.ComparisonFunc);
    ci.minLod = s.MinLOD;
    ci.maxLod = s.MaxLOD;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

    VkSamplerReductionModeCreateInfo redCi = { VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO };
    if (d->hasSamplerFilterMinmax &&
        (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MINIMUM || reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MAXIMUM)) {
        redCi.reductionMode = (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MINIMUM)
                                  ? VK_SAMPLER_REDUCTION_MODE_MIN
                                  : VK_SAMPLER_REDUCTION_MODE_MAX;
        ci.pNext = &redCi;
    }

    slot->kind = EpiVk12DescKind::Sampler;
    if (d->vk.CreateSampler(d->dev, &ci, nullptr, &slot->sampler) == VK_SUCCESS) {
        slot->descFlags |= EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CopyDescriptorsSimple(
    D3D12DDI_HDEVICE hDev,
    UINT numDescriptors,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dstStart,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE srcStart,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE)
{
    if (!numDescriptors || !dstStart.ptr || !srcStart.ptr) return;
    EpiVk12Device* d = Dev(hDev);
    auto* dst = reinterpret_cast<EpiVk12Descriptor*>(dstStart.ptr);
    const auto* src = reinterpret_cast<const EpiVk12Descriptor*>(srcStart.ptr);
    for (UINT i = 0; i < numDescriptors; ++i) {
        DestroyDescriptorSlot(d, dst[i]);
        dst[i] = src[i];
        // Non-owning copy: source heap retains ownership of VkImageView / VkSampler / VkBufferView.
        dst[i].descFlags &= (uint8_t)~EPI_VK12_DESC_FLAG_OWNS_VK;
    }
}

static void APIENTRY Vk12CopyDescriptors(
    D3D12DDI_HDEVICE hDev,
    UINT numDstRanges,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE* pDstStarts,
    const UINT* pDstSizes,
    UINT numSrcRanges,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE* pSrcStarts,
    const UINT* pSrcSizes,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
    UINT di = 0, doff = 0, si = 0, soff = 0;
    while (di < numDstRanges && si < numSrcRanges) {
        const UINT dlen = pDstSizes ? pDstSizes[di] : 1u;
        const UINT slen = pSrcSizes ? pSrcSizes[si] : 1u;
        const UINT drem = dlen - doff;
        const UINT srem = slen - soff;
        const UINT n = drem < srem ? drem : srem;
        if (n > 0) {
            D3D12DDI_CPU_DESCRIPTOR_HANDLE ds = { pDstStarts[di].ptr + (SIZE_T)doff * EPI_VK12_DESCRIPTOR_STRIDE };
            D3D12DDI_CPU_DESCRIPTOR_HANDLE ss = { pSrcStarts[si].ptr + (SIZE_T)soff * EPI_VK12_DESCRIPTOR_STRIDE };
            Vk12CopyDescriptorsSimple(hDev, n, ds, ss, type);
        }
        doff += n;
        soff += n;
        if (doff >= dlen) { ++di; doff = 0; }
        if (soff >= slen) { ++si; soff = 0; }
    }
}

// ---- Fences ----

static SIZE_T APIENTRY Vk12CalcPrivateFenceSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_FENCE*)
{
    return sizeof(EpiVk12Fence);
}

static HRESULT APIENTRY Vk12CreateFence(
    D3D12DDI_HDEVICE,
    D3D12DDI_HFENCE hFence,
    const D3D12DDIARG_CREATE_FENCE* pDesc)
{
    if (!hFence.pDrvPrivate || !pDesc) return E_INVALIDARG;
    auto* f = new (hFence.pDrvPrivate) EpiVk12Fence();
    f->fenceCount = pDesc->FenceCount;
    if (pDesc->FenceCount > 0 && pDesc->Fences) {
        f->valueGpuVa = pDesc->Fences[0].FenceValue.BaseAddress;
        f->monitoredGpuVa = pDesc->Fences[0].FenceMonitoredValue.BaseAddress;
        f->flags = pDesc->Fences[0].Flags;
    }
    return S_OK;
}

static void APIENTRY Vk12DestroyFence(D3D12DDI_HDEVICE, D3D12DDI_HFENCE hFence)
{
    auto* f = static_cast<EpiVk12Fence*>(hFence.pDrvPrivate);
    if (f) f->~EpiVk12Fence();
}
