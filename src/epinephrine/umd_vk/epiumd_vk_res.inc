// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - resources: creation, sharing, mapping, copies.
// Part of epiumd_vk_dev.cpp.

static SIZE_T APIENTRY VkCalcPrivateResourceSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATERESOURCE*) { return sizeof(EpiVkResource); }
static SIZE_T APIENTRY VkCalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE*) { return sizeof(EpiVkResource); }

// ---- Destruction ----

// Frees everything a resource owns and leaves it empty.
static void ReleaseResource(EpiVkDevice* d, EpiVkResource* r)
{
    // The runtime has unbound the resource before.
    for (EpiVkStageBind& s : d->stage) std::replace(std::begin(s.cb), std::end(s.cb), r, (EpiVkResource*)nullptr);
    std::replace(std::begin(d->vb), std::end(d->vb), r, (EpiVkResource*)nullptr);
    std::replace(std::begin(d->so), std::end(d->so), r, (EpiVkResource*)nullptr);
    if (d->ib == r) d->ib = nullptr;
    if (r->soCounter) { d->freeCounters.push_back(r->soCounter); r->soCounter = 0; }

    EpiVkResBody& b = r->b;
    if (b.hAlloc) {
        const bool others = b.kmdOpened || (r->miscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
        if (others && b.imgDirtyToKmd) SyncImageToKmd(d, r);
        SubmitAndWait(d, "destroy surface");
        if (!d->deviceLost) FinishPublish(r);
        d->kmdResources.erase(std::remove(d->kmdResources.begin(), d->kmdResources.end(), r), d->kmdResources.end());
        Discard(d, VK_OBJECT_TYPE_BUFFER, b.kmdBuf);
        Discard(d, VK_OBJECT_TYPE_DEVICE_MEMORY, b.kmdMem);
        if (b.kmdMap) {
            D3DDDICB_UNLOCK2 ul = { b.hAlloc };
            (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
        }
        b.kmdMap = nullptr;
        b.trailer = nullptr;
        // Release outer KMD allocation after retiring all GPU references & Turnip imports. While a lost device may still
        // be drawing, leave it to the runtime, which destroys the kernel device after DestroyDevice.
        if (d->kt->pfnDeallocate2Cb && r->hRt.handle && !d->gpuPending) {
            D3DDDICB_DEALLOCATE2 da = {};
            da.hResource = r->hRt.handle;
            (void)d->kt->pfnDeallocate2Cb(d->hRtDevice.handle, &da);
        }
        b.hAlloc = 0;
    }
    // Discard VkImage / VkBuffer before releasing tiled state so vkDestroyImage/vkDestroyBuffer always
    // precedes any deferred vkFreeMemory of tile-pool backing chunks in the frame-slot trash queue.
    Discard(d, VK_OBJECT_TYPE_IMAGE, b.img);
    DiscardSubAlloc(d, b.imgAlloc, b.imgBytes);
    Discard(d, VK_OBJECT_TYPE_IMAGE, b.nv12UvImg);
    DiscardSubAlloc(d, b.nv12UvAlloc, b.nv12UvBytes);
    ReleaseTiledResource(d, r);
    StoreDiscard(d, b.store);
    if (d->slots[d->curSlot].trashBytes > EPI_VK_TRASH_BYTES) SubmitAsync(d, "trash");
}

// ---- Creation ----

// KMD allocation for a surface that is scanned out, presented or shared.
static HRESULT CreateSurface(EpiVkDevice* d, EpiVkResource* r, const D3D11DDIARG_CREATERESOURCE* c)
{
    const bool primary = c->pPrimaryDesc != nullptr;
    const bool shared = (c->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
    const bool rgb32 = !r->isNv12 && r->fmtInfo.blockW == 1u && r->fmtInfo.blockBytes == 4u;
    const UINT pitch = r->isNv12 ? EpiVkNv12RowPitch(r->width) : (rgb32 ? EpiSurfacePitch32(r->width) : RowBytes(r, 0));
    const UINT rows = rgb32 ? EpiSurfaceRows(r->height) : Rows(r, 0);
    const ULONG rawBytes = r->isNv12
        ? (ULONG)(EpiVkAlignUp(EpiVkNv12LinearMip(r->width, r->height, 0).bytes, 256u) * r->arraySize)
        : (pitch * rows);
    const ULONG pixelBytes = (rawBytes + 0xFFFu) & ~0xFFFu;

    // Primaries MUST live in physically contiguous VidMem (not Aperture) for zero-copy W-4b 60 Hz MDP flip
    // and non-cacheable GPU coherency; non-primary shared surfaces stay CPUVIS (uncached Aperture).
    EPI_VK_ALLOC_DESC ad = {};
    ad.Magic = EPI_VK_ALLOC_MAGIC;
    ad.Flags = (primary ? EPI_VK_ALLOC_PRIMARY : EPI_VK_ALLOC_CPUVIS | EPI_VK_ALLOC_TRAILER) | (shared ? EPI_VK_ALLOC_SHARED : 0u);
    ad.Width = r->width;
    ad.Height = r->height;
    ad.Pitch = pitch;
    ad.Format = EpiVkDdiFormat(r->format);
    if (primary) {
        ad.SourceId = c->pPrimaryDesc->VidPnSourceId;
        ad.RefreshRate.Numerator = c->pPrimaryDesc->ModeDesc.RefreshRate.Numerator;
        ad.RefreshRate.Denominator = c->pPrimaryDesc->ModeDesc.RefreshRate.Denominator;
    }
    ad.SizeBytes = pixelBytes + (primary ? 0u : EPI_SURFACE_TRAILER_BYTES);

    EPI_VK_WARP_RES_DESC rd = {};
    rd.Magic = EPI_VK_WARP_MAGIC;
    rd.Bytes = sizeof(rd);
    rd.Blob.Dim = (UINT)r->dim;
    rd.Blob.Width = r->width;
    rd.Blob.Height = r->height;
    rd.Blob.Depth = r->depth;
    rd.Blob.Format = (UINT)r->format;
    rd.Blob.Pitch = pitch;
    rd.Blob.Bytes = rawBytes;
    rd.Blob.ArraySize = r->arraySize;
    rd.Blob.MipLevels = r->mipLevels;
    rd.Blob.Usage = r->usage;
    rd.Blob.BindFlags = r->bindFlags;
    rd.Blob.Samples = 1;
    rd.Blob.Rest[10] = 0x00280080u;

    D3DDDI_ALLOCATIONINFO2 ai = {};
    ai.pPrivateDriverData = &ad;
    ai.PrivateDriverDataSize = sizeof(ad);
    ai.VidPnSourceId = ad.SourceId;
    ai.Flags.Primary = primary ? 1u : 0u;

    D3DDDICB_ALLOCATE al = {};
    al.pPrivateDriverData = &rd;
    al.PrivateDriverDataSize = sizeof(rd);
    al.hResource = r->hRt.handle;
    al.NumAllocations = 1;
    al.pAllocationInfo2 = &ai;
    const HRESULT hr = d->kt->pfnAllocateCb(d->hRtDevice.handle, &al);
    if (FAILED(hr)) {
        EpiVkLog("AllocateCb %ux%u fmt=%u prim=%d sh=%d bytes=0x%X -> 0x%08X", r->width, r->height, (UINT)r->format,
                 (int)primary, (int)shared, ad.SizeBytes, (UINT)hr);
        return hr;
    }
    EpiVkResBody& b = r->b;
    b.hAlloc = ai.hAllocation;
    b.hKMResource = al.hKMResource;
    b.kmdBytes = pixelBytes;
    b.kmdPitch = pitch;
    d->kmdResources.push_back(r);
    const bool usable = AttachSurface(d, b, ad.SizeBytes, !primary, !primary);

    static volatile LONG s_Logged;
    if (!b.kmdBuf) {
        EpiVkLog("CreateKmdRes %ux%u fmt=%u pitch=%u prim=%d sh=%d hAlloc=0x%X va=0x%llX imp=0 stamp=%d", r->width, r->height,
                 (UINT)r->format, pitch, (int)primary, (int)shared, b.hAlloc, (unsigned long long)b.kmdGpuVa, (int)HasStamp(b));
    } else if (InterlockedIncrement(&s_Logged) <= 16) {
        EpiVkLogVerbose("CreateKmdRes %ux%u fmt=%u pitch=%u prim=%d sh=%d hAlloc=0x%X va=0x%llX imp=1 stamp=%d", r->width, r->height,
                 (UINT)r->format, pitch, (int)primary, (int)shared, b.hAlloc, (unsigned long long)b.kmdGpuVa, (int)HasStamp(b));
    }
    return usable ? S_OK : E_OUTOFMEMORY;
}

// Slices for a new buffer. Dynamic buffers and small DEFAULT constant buffers (updated via UpdateSubresourceUP) get
// multiple slices in advance so per-draw updates rename in CPU memory without stalling or growing mid-frame.
static uint32_t FirstSlices(const EpiVkResource* r)
{
    const bool dynamic = r->usage == D3D10_DDI_USAGE_DYNAMIC;
    const bool smallDefaultCb = r->usage == D3D10_DDI_USAGE_DEFAULT &&
                                (r->bindFlags & D3D10_DDI_BIND_CONSTANT_BUFFER) != 0u &&
                                r->width <= 4096u;
    if (!dynamic && !smallDefaultCb) return 1u;
    return std::max<UINT>(1u, std::min<UINT>(16u, 4096u / (UINT)EpiVkAlignUp(std::max<UINT>(r->width, 1u), 256u)));
}

static void APIENTRY VkCreateResource(D3D10DDI_HDEVICE hDev, const D3D11DDIARG_CREATERESOURCE* c,
                                      D3D10DDI_HRESOURCE hRes, D3D10DDI_HRTRESOURCE hRt)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = new (hRes.pDrvPrivate) EpiVkResource();
    r->hRt = hRt;
    r->dim = c->ResourceDimension;
    r->format = c->Format;
    r->fmtInfo = EpiVkGetFormatInfo(EpiVkImageFormat(c->Format, (c->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL) != 0));
    r->mipLevels = std::max(1u, c->MipLevels);
    r->arraySize = std::max(1u, c->ArraySize);
    r->samples = std::max(1u, c->SampleDesc.Count);
    r->bindFlags = c->BindFlags;
    r->miscFlags = c->MiscFlags;
    r->usage = c->Usage;
    r->mapFlags = c->MapFlags;
    r->byteStride = c->ByteStride;
    r->isBuffer = c->ResourceDimension == D3D10DDIRESOURCE_BUFFER;
    r->isStaging = !r->isBuffer && c->Usage == D3D10_DDI_USAGE_STAGING;
    r->isNv12 = !r->isBuffer && EpiVkIsNv12(c->Format);
    r->isTilePool = (c->MiscFlags & D3DWDDM1_3DDI_RESOURCE_MISC_TILE_POOL) != 0u;
    r->isTiled = (c->MiscFlags & D3DWDDM1_3DDI_RESOURCE_MISC_TILED) != 0u;
    if (c->pMipInfoList) {
        r->width = std::max(1u, c->pMipInfoList[0].TexelWidth);
        r->height = std::max(1u, c->pMipInfoList[0].TexelHeight);
        r->depth = std::max(1u, c->pMipInfoList[0].TexelDepth);
    }
    if (c->DecoderBufferType != D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN || (c->BindFlags & D3D11_DDI_BIND_DECODER)) {
        EpiVkLogVerbose("CreateResource(VIDEO) dim=%u %ux%u fmt=%u usage=%u bind=0x%X misc=0x%X decBuf=%u",
                        (UINT)r->dim, r->width, r->height, (UINT)r->format, r->usage, r->bindFlags, r->miscFlags,
                        (UINT)c->DecoderBufferType);
    }

    HRESULT hr = S_OK;
    if ((r->isTilePool || r->isTiled) && !d->hasSparseResidency) {
        SetError(d, E_INVALIDARG);
        return;
    }
    if (r->isTilePool) {
        // Tile pool buffers may start at 0 bytes and grow via ResizeTilePool.
        r->width = c->pMipInfoList ? c->pMipInfoList[0].TexelWidth : 0u;
        if (!CreateTilePool(d, r)) hr = E_OUTOFMEMORY;
    } else if (r->isBuffer && r->isTiled) {
        if (!CreateTiledBuffer(d, r)) hr = E_OUTOFMEMORY;
    } else if (r->isBuffer) {
        if (!StoreInit(d, r->b.store, r->width, 256u, FirstSlices(r))) hr = E_OUTOFMEMORY;
        else if (c->pInitialDataUP && c->pInitialDataUP[0].pSysMem) memcpy(r->b.store.map, c->pInitialDataUP[0].pSysMem, r->width);
    } else if (r->isStaging) {
        const uint64_t stagingBytes = r->isNv12
            ? EpiVkNv12LinearTotal(r->width, r->height, r->mipLevels, r->arraySize)
            : EpiVkLinearTotal(LinearDesc(r));
        const uint32_t stagingAlign = r->isNv12 ? 256u : EpiVkLinearAlign(r->fmtInfo.blockBytes);
        if (!StoreInit(d, r->b.store, stagingBytes, stagingAlign, 1u)) hr = E_OUTOFMEMORY;
    } else {
        if (!CreateImage(d, r)) hr = E_OUTOFMEMORY;
        else if (c->pPrimaryDesc || (c->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) || (c->BindFlags & D3D10_DDI_BIND_PRESENT))
            hr = CreateSurface(d, r, c);
    }
    if (FAILED(hr)) {
        EpiVkLog("CreateResource dim=%u %ux%ux%u fmt=%u usage=%u bind=0x%X misc=0x%X -> 0x%08X", (UINT)r->dim, r->width, r->height,
                 r->depth, (UINT)r->format, r->usage, r->bindFlags, r->miscFlags, (UINT)hr);
        ReleaseResource(d, r);   // the runtime does not destroy a resource whose creation has failed
        SetError(d, d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_OUTOFMEMORY);
        return;
    }
    if (c->pInitialDataUP && !r->isBuffer) {
        for (UINT s = 0; s < r->mipLevels * r->arraySize; ++s) {
            const auto& in = c->pInitialDataUP[s];
            UploadTexture(d, r, s, nullptr, in.pSysMem, in.SysMemPitch, in.SysMemSlicePitch);
        }
    }
}

static void APIENTRY VkOpenResource(D3D10DDI_HDEVICE hDev, const D3D10DDIARG_OPENRESOURCE* o,
                                    D3D10DDI_HRESOURCE hRes, D3D10DDI_HRTRESOURCE hRt)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = new (hRes.pDrvPrivate) EpiVkResource();
    r->hRt = hRt;
    if (o->NumAllocations != 1 || !o->pOpenAllocationInfo2) {
        EpiVkLog("OpenResource with %u allocations", o->NumAllocations);
        SetError(d, E_INVALIDARG);
        return;
    }
    const D3DDDI_OPENALLOCATIONINFO2& oi = o->pOpenAllocationInfo2[0];
    const EPI_VK_WARP_RES_DESC* rd = static_cast<const EPI_VK_WARP_RES_DESC*>(o->pPrivateDriverData);
    const EPI_VK_ALLOC_DESC* ad = static_cast<const EPI_VK_ALLOC_DESC*>(oi.pPrivateDriverData);
    if (!ad || oi.PrivateDriverDataSize != sizeof(*ad) || ad->Magic != EPI_VK_ALLOC_MAGIC) ad = nullptr;
    if (!rd || o->PrivateDriverDataSize != sizeof(*rd) || rd->Magic != EPI_VK_WARP_MAGIC) rd = nullptr;

    // The allocation is described by the KMD (primary, GDI surface) or by the UMD that made it (WARP or this one).
    EpiVkResBody& b = r->b;
    uint64_t allocBytes = 0;
    if (ad) {
        b.kmdCached = (ad->Flags & EPI_VK_ALLOC_CACHED) != 0;
        allocBytes = ((uint64_t)ad->SizeBytes + 0xFFFu) & ~0xFFFull;
    }
    const bool trailer = ad && (ad->Flags & EPI_VK_ALLOC_TRAILER) && allocBytes > EPI_SURFACE_TRAILER_BYTES;
    if (rd) {
        r->dim = (D3D10DDIRESOURCE_TYPE)rd->Blob.Dim;
        r->width = rd->Blob.Width;
        r->height = rd->Blob.Height;
        r->depth = std::max(1u, rd->Blob.Depth);
        r->arraySize = std::max(1u, rd->Blob.ArraySize);
        r->mipLevels = std::max(1u, rd->Blob.MipLevels);
        r->format = (DXGI_FORMAT)rd->Blob.Format;
        r->bindFlags = rd->Blob.BindFlags;
        b.kmdPitch = rd->Blob.Pitch;
        if (!allocBytes) allocBytes = ((uint64_t)rd->Blob.Bytes + 0xFFFu) & ~0xFFFull;
    } else if (ad) {
        r->width = ad->Width;
        r->height = ad->Height;
        r->format = (ad->Format == EPI_D3DDDIFMT_NV12) ? DXGI_FORMAT_NV12
                  : (ad->Format == D3DDDIFMT_X8R8G8B8) ? DXGI_FORMAT_B8G8R8X8_UNORM
                  : (ad->Format == D3DDDIFMT_A8B8G8R8) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        r->bindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
        b.kmdPitch = ad->Pitch;
    } else {
        EpiVkLog("OpenResource unknown priv (%u, %u)", o->PrivateDriverDataSize, oi.PrivateDriverDataSize);
        SetError(d, E_INVALIDARG);
        return;
    }
    r->isNv12 = EpiVkIsNv12(r->format);
    r->miscFlags |= D3D10_DDI_RESOURCE_MISC_SHARED;
    r->fmtInfo = EpiVkGetFormatInfo(r->format);
    b.kmdBytes = (ULONG)(allocBytes - (trailer ? EPI_SURFACE_TRAILER_BYTES : 0u));

    // The pixels have to be inside the allocation, whatever the private data says.
    const uint64_t minPitch = r->isNv12 ? r->width : RowBytes(r, 0);
    const uint64_t need = r->isNv12
        ? (EpiVkAlignUp((uint64_t)b.kmdPitch * (r->height + EpiVkNv12UvDim(r->height)), 256u) * (r->arraySize - 1u) +
           (uint64_t)b.kmdPitch * (r->height + EpiVkNv12UvDim(r->height)))
        : ((uint64_t)b.kmdPitch * Rows(r, 0));
    if (r->width == 0 || r->height == 0 || r->width > 16384 || r->height > 16384 || b.kmdPitch < minPitch ||
        need == 0 || need > b.kmdBytes) {
        EpiVkLog("OpenResource invalid bounds %ux%u arr=%u fmt=%u pitch=%u req=0x%llX alloc=0x%X", r->width, r->height,
                 r->arraySize, (UINT)r->format, b.kmdPitch, (unsigned long long)need, b.kmdBytes);
        SetError(d, E_INVALIDARG);
        return;
    }

    b.hAlloc = oi.hAllocation;
    b.kmdOpened = true;
    b.kmdDirtyToImg = true;
    d->kmdResources.push_back(r);
    const bool ok = CreateImage(d, r) && AttachSurface(d, b, allocBytes, trailer, ad && (ad->Flags & EPI_VK_ALLOC_CPUVIS));

    static volatile LONG s_Logged;
    if (!ok) {
        EpiVkLog("OpenKmdRes FAILED %ux%u fmt=%u pitch=%u cached=%d hAlloc=0x%X va=0x%llX imp=%d map=%d trailer=%d", r->width, r->height,
                 (UINT)r->format, b.kmdPitch, (int)b.kmdCached, b.hAlloc, (unsigned long long)b.kmdGpuVa,
                 (int)(b.kmdBuf != VK_NULL_HANDLE), (int)(b.kmdMap != nullptr), (int)trailer);
    } else if (InterlockedIncrement(&s_Logged) <= 16) {
        EpiVkLogVerbose("OpenKmdRes %ux%u fmt=%u pitch=%u cached=%d hAlloc=0x%X va=0x%llX imp=%d map=%d trailer=%d", r->width, r->height,
                 (UINT)r->format, b.kmdPitch, (int)b.kmdCached, b.hAlloc, (unsigned long long)b.kmdGpuVa,
                 (int)(b.kmdBuf != VK_NULL_HANDLE), (int)(b.kmdMap != nullptr), (int)trailer);
    }
    if (!ok) {
        r->hRt.handle = nullptr;   // the runtime closes what it has opened
        ReleaseResource(d, r);
        SetError(d, E_OUTOFMEMORY);
    }
}

static void APIENTRY VkDestroyResource(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r) return;
    ReleaseResource(d, r);
    r->~EpiVkResource();
}

// ---- Map ----

// Reads one subresource of an image back into the transfer area.
static bool ReadBack(EpiVkDevice* d, EpiVkResource* r, UINT sub, const EpiVkLinearSub& l)
{
    const UINT mip = sub % r->mipLevels, layer = sub / r->mipLevels;
    if (!EnsureImage(d, r, false) || !BeginTransfer(d, nullptr, &r->b.use)) return false;
    Touch(d, r->b, false);
    if (r->isNv12) {
        const UINT mw = EpiVkMipDim(r->width, mip), mh = EpiVkMipDim(r->height, mip);
        VkBufferImageCopy yReg = {};
        yReg.bufferOffset = r->b.store.offset;
        yReg.bufferRowLength = l.rowPitch;
        yReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
        yReg.imageExtent = { mw, mh, 1 };
        VkBufferImageCopy uvReg = {};
        uvReg.bufferOffset = r->b.store.offset + EpiVkNv12UvOffset(l.rowPitch, mh);
        uvReg.bufferRowLength = l.rowPitch / 2u;
        uvReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
        uvReg.imageExtent = { EpiVkNv12UvDim(mw), EpiVkNv12UvDim(mh), 1 };
        d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_GENERAL, r->b.store.buf, 1, &yReg);
        d->vk.CmdCopyImageToBuffer(d->cmd, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, r->b.store.buf, 1, &uvReg);
    } else {
        VkBufferImageCopy reg = {};
        reg.bufferOffset = r->b.store.offset;
        reg.bufferRowLength = PitchToTexels(r->fmtInfo, l.rowPitch);
        reg.imageSubresource = { BufferAspect(r->fmtInfo), mip, layer, 1 };
        reg.imageExtent = { EpiVkMipDim(r->width, mip), EpiVkMipDim(r->height, mip), l.slices };
        d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_GENERAL, r->b.store.buf, 1, &reg);
    }
    SubmitAndWait(d, "map texture");
    return !d->deviceLost;
}

static void APIENTRY VkResourceMap(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes, UINT sub, D3D10_DDI_MAP mapType,
                                   UINT flags, D3D10DDI_MAPPED_SUBRESOURCE* pMap)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r || !pMap) return;
    EpiVkStore& st = r->b.store;
    pMap->pData = nullptr;

    bool ok = true;
    if (r->isBuffer || r->isStaging) {
        if (mapType == D3D10_DDI_MAP_WRITE_DISCARD) {
            ok = RenameBuffer(d, r);
        } else {
            const uint64_t waitSerial = mapType == D3D10_DDI_MAP_READ ? r->b.lastWrite
                                      : (mapType != D3D10_DDI_MAP_WRITE_NOOVERWRITE ? StoreCurUse(st) : 0ULL);
            if (waitSerial > d->completed) {
                ReapCompletedSlots(d);
                if (waitSerial > d->completed) {
                    if (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT) {
                        if (waitSerial >= d->serial && d->cmdRecording) (void)SubmitAsync(d, "map donotwait");
                        ReapCompletedSlots(d);
                        if (d->deviceLost) { SetError(d, D3DDDIERR_DEVICEREMOVED); return; }
                        if (waitSerial > d->completed) {
                            SetError(d, DXGI_DDI_ERR_WASSTILLDRAWING);
                            return;
                        }
                    } else {
                        EnsureSerialDone(d, waitSerial, "map");
                    }
                }
            }
        }
        if (r->isBuffer) {
            pMap->pData = st.map;
            pMap->RowPitch = pMap->DepthPitch = (UINT)st.bytes;
        } else {
            const EpiVkLinearSub l = r->isNv12
                ? EpiVkNv12LinearSubresource(r->width, r->height, r->mipLevels, sub)
                : EpiVkLinearSubresource(LinearDesc(r), sub);
            pMap->pData = st.map + l.offset;
            pMap->RowPitch = l.rowPitch;
            pMap->DepthPitch = l.slicePitch;
        }
    } else {
        const EpiVkLinearSub l = r->isNv12
            ? EpiVkNv12LinearMip(r->width, r->height, sub % r->mipLevels)
            : EpiVkLinearMip(LinearDesc(r), sub % r->mipLevels);
        const uint32_t align = r->isNv12 ? 256u : EpiVkLinearAlign(r->fmtInfo.blockBytes);
        ok = StoreReserve(d, st, l.bytes, align);
        if (ok && mapType != D3D10_DDI_MAP_WRITE_DISCARD && mapType != D3D10_DDI_MAP_WRITE_NOOVERWRITE) ok = ReadBack(d, r, sub, l);
        pMap->pData = st.map;
        pMap->RowPitch = l.rowPitch;
        pMap->DepthPitch = l.slicePitch;
    }
    if (d->deviceLost) { SetError(d, D3DDDIERR_DEVICEREMOVED); return; }
    if (!ok || !pMap->pData) {
        EpiVkLog("Map dim=%u %ux%u fmt=%u type=%u failed", (UINT)r->dim, r->width, r->height, (UINT)r->format, (UINT)mapType);
        pMap->pData = nullptr;
        SetError(d, E_OUTOFMEMORY);
        return;
    }
    r->mappedType = mapType;
    r->isMapped = true;
}

static void APIENTRY VkResourceUnmap(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes, UINT sub)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r || !r->isMapped) return;
    r->isMapped = false;
    if (r->isBuffer || r->isStaging || r->mappedType == D3D10_DDI_MAP_READ) return;

    const UINT mip = sub % r->mipLevels, layer = sub / r->mipLevels;
    const EpiVkLinearSub l = r->isNv12
        ? EpiVkNv12LinearMip(r->width, r->height, mip)
        : EpiVkLinearMip(LinearDesc(r), mip);
    if (!EnsureImage(d, r, r->mipLevels * r->arraySize == 1u) || !BeginTransfer(d, &r->b.use, nullptr)) return;
    Touch(d, r->b, true);
    if (r->isNv12) {
        const UINT mw = EpiVkMipDim(r->width, mip), mh = EpiVkMipDim(r->height, mip);
        VkBufferImageCopy yReg = {};
        yReg.bufferOffset = r->b.store.offset;
        yReg.bufferRowLength = l.rowPitch;
        yReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
        yReg.imageExtent = { mw, mh, 1 };
        VkBufferImageCopy uvReg = {};
        uvReg.bufferOffset = r->b.store.offset + EpiVkNv12UvOffset(l.rowPitch, mh);
        uvReg.bufferRowLength = l.rowPitch / 2u;
        uvReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
        uvReg.imageExtent = { EpiVkNv12UvDim(mw), EpiVkNv12UvDim(mh), 1 };
        d->vk.CmdCopyBufferToImage(d->cmd, r->b.store.buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &yReg);
        d->vk.CmdCopyBufferToImage(d->cmd, r->b.store.buf, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &uvReg);
    } else {
        VkBufferImageCopy reg = {};
        reg.bufferOffset = r->b.store.offset;
        reg.bufferRowLength = PitchToTexels(r->fmtInfo, l.rowPitch);
        reg.imageSubresource = { BufferAspect(r->fmtInfo), mip, layer, 1 };
        reg.imageExtent = { EpiVkMipDim(r->width, mip), EpiVkMipDim(r->height, mip), l.slices };
        d->vk.CmdCopyBufferToImage(d->cmd, r->b.store.buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    }
    StoreMarkUse(r->b.store, d->serial);
    ImageWritten(r);
}

static BOOL APIENTRY VkResourceIsStagingBusy(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes)
{
    EpiVkDevice* d = Dev(hDev);
    const EpiVkResource* r = Res(hRes);
    if (!r) return FALSE;
    ReapCompletedSlots(d);
    return r->b.lastUse > d->completed;
}

// ---- Updates and copies ----

static void APIENTRY VkResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstSub,
                                                   const D3D10_DDI_BOX* pBox, const VOID* pSysMem, UINT rowPitch,
                                                   UINT depthPitch, UINT copyFlags)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hDst);
    if (!r || !pSysMem || PredicateSkips(d)) return;
    ++d->cntCopies;
    if (r->isBuffer) {
        if (pBox && (pBox->left < 0 || pBox->right <= pBox->left || pBox->bottom <= pBox->top || pBox->back <= pBox->front)) return;
        const uint64_t off = pBox ? (uint64_t)pBox->left : 0u;
        UpdateBuffer(d, r, off, pBox ? (uint64_t)(pBox->right - pBox->left) : r->b.store.bytes, pSysMem, copyFlags);
    } else {
        UploadTexture(d, r, dstSub, pBox, pSysMem, rowPitch, depthPitch);
    }
}

// Part of a texture in texels, and in texel blocks for the memory layout
struct EpiVkRegion {
    UINT sub, mip, layer;
    UINT x, y, z, w, h, d;
};

// Offset of a region in a staging texture, and its position and size for a copy from or to an image.
static VkBufferImageCopy StagingRegion(const EpiVkResource* staging, const EpiVkRegion& s, const EpiVkResource* image, const EpiVkRegion& i)
{
    const EpiVkFormatInfo& f = staging->fmtInfo;
    const EpiVkLinearSub l = EpiVkLinearSubresource(LinearDesc(staging), s.sub);
    VkBufferImageCopy reg = {};
    reg.bufferOffset = staging->b.store.offset + l.offset + (uint64_t)s.z * l.slicePitch + (uint64_t)(s.y / f.blockH) * l.rowPitch +
                       (uint64_t)(s.x / f.blockW) * f.blockBytes;
    // In texels of the image, whose blocks may have another shape than those of the staging texture
    reg.bufferRowLength = PitchToTexels(image->fmtInfo, l.rowPitch);
    reg.bufferImageHeight = l.rows * image->fmtInfo.blockH;
    reg.imageSubresource = { BufferAspect(image->fmtInfo), i.mip, i.layer, 1 };
    reg.imageOffset = { (int32_t)i.x, (int32_t)i.y, (int32_t)i.z };
    reg.imageExtent = { i.w, i.h, i.d };
    return reg;
}

static void CopyStagingToStaging(EpiVkDevice* d, EpiVkResource* dst, const EpiVkRegion& t, EpiVkResource* src, const EpiVkRegion& s)
{
    const EpiVkFormatInfo& f = src->fmtInfo;
    const EpiVkFormatInfo& g = dst->fmtInfo;
    const EpiVkLinearSub ls = EpiVkLinearSubresource(LinearDesc(src), s.sub), lt = EpiVkLinearSubresource(LinearDesc(dst), t.sub);
    const UINT rows = (s.h + f.blockH - 1u) / f.blockH, rowBytes = (s.w + f.blockW - 1u) / f.blockW * f.blockBytes;
    std::vector<VkBufferCopy> c;
    c.reserve((size_t)rows * s.d);
    for (UINT z = 0; z < s.d; ++z) {
        for (UINT y = 0; y < rows; ++y) {
            c.push_back({ src->b.store.offset + ls.offset + (uint64_t)(s.z + z) * ls.slicePitch + (uint64_t)(s.y / f.blockH + y) * ls.rowPitch +
                              (uint64_t)(s.x / f.blockW) * f.blockBytes,
                          dst->b.store.offset + lt.offset + (uint64_t)(t.z + z) * lt.slicePitch + (uint64_t)(t.y / g.blockH + y) * lt.rowPitch +
                              (uint64_t)(t.x / g.blockW) * g.blockBytes,
                          rowBytes });
        }
    }
    d->vk.CmdCopyBuffer(d->cmd, src->b.store.buf, dst->b.store.buf, (uint32_t)c.size(), c.data());
}

// Copies between a depth and a colour format of the same size go through memory: Vulkan has no direct copy for them.
static bool CopyThroughBuffer(EpiVkDevice* d, EpiVkResource* dst, const EpiVkRegion& t, EpiVkResource* src, const EpiVkRegion& s)
{
    const UINT pitch = EpiVkLinearPitch(s.w * src->fmtInfo.blockBytes, src->fmtInfo.blockBytes);
    EpiVkStore& st = dst->b.store;
    if (!StoreReserve(d, st, (uint64_t)pitch * s.h * s.d, 256u)) return false;
    if (!EnsureImage(d, src, false) || !EnsureImage(d, dst, false) || !BeginTransfer(d, &dst->b.use, &src->b.use)) return false;
    Touch(d, src->b, false);
    Touch(d, dst->b, true);
    VkBufferImageCopy reg = {};
    reg.bufferOffset = st.offset;
    reg.bufferRowLength = PitchToTexels(src->fmtInfo, pitch);
    reg.imageSubresource = { BufferAspect(src->fmtInfo), s.mip, s.layer, 1 };
    reg.imageOffset = { (int32_t)s.x, (int32_t)s.y, (int32_t)s.z };
    reg.imageExtent = { s.w, s.h, s.d };
    d->vk.CmdCopyImageToBuffer(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, st.buf, 1, &reg);
    Barrier(d);
    if (!d->cmdRecording) return false;
    Touch(d, dst->b, true);
    reg.imageSubresource = { BufferAspect(dst->fmtInfo), t.mip, t.layer, 1 };
    reg.imageOffset = { (int32_t)t.x, (int32_t)t.y, (int32_t)t.z };
    d->vk.CmdCopyBufferToImage(d->cmd, st.buf, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    StoreMarkUse(st, d->serial);
    return true;
}

// Makes both sides ready. `whole`: the copy replaces everything in dst.
static bool PrepareCopy(EpiVkDevice* d, EpiVkResource* dst, EpiVkResource* src, bool whole)
{
    if (src->b.img && !EnsureImage(d, src, false)) return false;
    if (dst->b.img && !EnsureImage(d, dst, whole)) return false;
    if (!BeginTransfer(d, &dst->b.use, &src->b.use)) return false;
    Touch(d, src->b, false);
    Touch(d, dst->b, true);
    return true;
}

// `prepared`: PrepareCopy has been called for these resources, and the subresources written since are different ones.
static void CopySubresource(EpiVkDevice* d, EpiVkResource* dst, UINT dstSub, UINT dstX, UINT dstY, UINT dstZ,
                            EpiVkResource* src, UINT srcSub, const D3D10_DDI_BOX* box, bool prepared)
{
    EpiVkRegion s = { srcSub, srcSub % src->mipLevels, srcSub / src->mipLevels }, t = { dstSub, dstSub % dst->mipLevels, dstSub / dst->mipLevels };
    if (s.layer >= src->arraySize || t.layer >= dst->arraySize) return;
    const EpiVkFormatInfo& f = src->fmtInfo;
    const EpiVkFormatInfo& g = dst->fmtInfo;
    const UINT sw = EpiVkMipDim(src->width, s.mip), sh = EpiVkMipDim(src->height, s.mip), sd = MipDepth(src, s.mip);
    const UINT tw = EpiVkMipDim(dst->width, t.mip), th = EpiVkMipDim(dst->height, t.mip), td = MipDepth(dst, t.mip);
    s.w = sw; s.h = sh; s.d = sd;
    if (box) {
        if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front) return;
        s.x = (UINT)box->left; s.y = (UINT)box->top; s.z = (UINT)box->front;
        s.w = (UINT)box->right - s.x; s.h = (UINT)box->bottom - s.y; s.d = (UINT)box->back - s.z;
    }
    t.x = dstX; t.y = dstY; t.z = dstZ;
    if (s.x >= sw || s.y >= sh || s.z >= sd || t.x >= tw || t.y >= th || t.z >= td) return;
    // Whole blocks: boxes in compressed textures may reach beyond a small mip level, and the two formats may have
    // different block shapes (BC data copied from or into an integer format).
    const UINT bw = std::min((s.w + f.blockW - 1u) / f.blockW, (tw - t.x + g.blockW - 1u) / g.blockW);
    const UINT bh = std::min((s.h + f.blockH - 1u) / f.blockH, (th - t.y + g.blockH - 1u) / g.blockH);
    s.d = t.d = std::min({ s.d, sd - s.z, td - t.z });
    s.w = std::min({ s.w, bw * f.blockW, sw - s.x });
    s.h = std::min({ s.h, bh * f.blockH, sh - s.y });
    t.w = std::min(bw * g.blockW, tw - t.x);
    t.h = std::min(bh * g.blockH, th - t.y);

    if (dst->isNv12 || src->isNv12) {
        if (!dst->isNv12 || !src->isNv12) return;
        const UINT uvSx = s.x / 2u, uvSy = s.y / 2u, uvTx = t.x / 2u, uvTy = t.y / 2u;
        const UINT uvW = EpiVkNv12UvDim(s.w), uvH = EpiVkNv12UvDim(s.h);
        if (!prepared) {
            const bool whole = dst != src && dst->mipLevels * dst->arraySize == 1u && !t.x && !t.y && t.w == tw && t.h == th;
            if (!PrepareCopy(d, dst, src, whole)) return;
        }
        if (dst->b.img && src->b.img) {
            VkImageCopy yc = {};
            yc.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, s.mip, s.layer, 1 };
            yc.srcOffset = { (int32_t)s.x, (int32_t)s.y, 0 };
            yc.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, t.mip, t.layer, 1 };
            yc.dstOffset = { (int32_t)t.x, (int32_t)t.y, 0 };
            yc.extent = { s.w, s.h, 1 };
            VkImageCopy uvc = yc;
            uvc.srcOffset = { (int32_t)uvSx, (int32_t)uvSy, 0 };
            uvc.dstOffset = { (int32_t)uvTx, (int32_t)uvTy, 0 };
            uvc.extent = { uvW, uvH, 1 };
            d->vk.CmdCopyImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &yc);
            d->vk.CmdCopyImage(d->cmd, src->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, dst->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &uvc);
        } else if (dst->b.img) {
            const EpiVkLinearSub ls = EpiVkNv12LinearSubresource(src->width, src->height, src->mipLevels, s.sub);
            VkBufferImageCopy yr = {};
            yr.bufferOffset = src->b.store.offset + ls.offset + (uint64_t)s.y * ls.rowPitch + s.x;
            yr.bufferRowLength = ls.rowPitch;
            yr.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, t.mip, t.layer, 1 };
            yr.imageOffset = { (int32_t)t.x, (int32_t)t.y, 0 };
            yr.imageExtent = { s.w, s.h, 1 };
            VkBufferImageCopy uvr = {};
            uvr.bufferOffset = src->b.store.offset + ls.offset + EpiVkNv12UvOffset(ls.rowPitch, sh) + (uint64_t)uvSy * ls.rowPitch + uvSx * 2u;
            uvr.bufferRowLength = ls.rowPitch / 2u;
            uvr.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, t.mip, t.layer, 1 };
            uvr.imageOffset = { (int32_t)uvTx, (int32_t)uvTy, 0 };
            uvr.imageExtent = { uvW, uvH, 1 };
            d->vk.CmdCopyBufferToImage(d->cmd, src->b.store.buf, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &yr);
            d->vk.CmdCopyBufferToImage(d->cmd, src->b.store.buf, dst->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &uvr);
        } else if (src->b.img) {
            const EpiVkLinearSub lt = EpiVkNv12LinearSubresource(dst->width, dst->height, dst->mipLevels, t.sub);
            VkBufferImageCopy yr = {};
            yr.bufferOffset = dst->b.store.offset + lt.offset + (uint64_t)t.y * lt.rowPitch + t.x;
            yr.bufferRowLength = lt.rowPitch;
            yr.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, s.mip, s.layer, 1 };
            yr.imageOffset = { (int32_t)s.x, (int32_t)s.y, 0 };
            yr.imageExtent = { s.w, s.h, 1 };
            VkBufferImageCopy uvr = {};
            uvr.bufferOffset = dst->b.store.offset + lt.offset + EpiVkNv12UvOffset(lt.rowPitch, th) + (uint64_t)uvTy * lt.rowPitch + uvTx * 2u;
            uvr.bufferRowLength = lt.rowPitch / 2u;
            uvr.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, s.mip, s.layer, 1 };
            uvr.imageOffset = { (int32_t)uvSx, (int32_t)uvSy, 0 };
            uvr.imageExtent = { uvW, uvH, 1 };
            d->vk.CmdCopyImageToBuffer(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.store.buf, 1, &yr);
            d->vk.CmdCopyImageToBuffer(d->cmd, src->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, dst->b.store.buf, 1, &uvr);
        } else {
            const EpiVkLinearSub ls = EpiVkNv12LinearSubresource(src->width, src->height, src->mipLevels, s.sub);
            const EpiVkLinearSub lt = EpiVkNv12LinearSubresource(dst->width, dst->height, dst->mipLevels, t.sub);
            std::vector<VkBufferCopy> c;
            c.reserve((size_t)s.h + uvH);
            for (UINT y = 0; y < s.h; ++y) {
                c.push_back({ src->b.store.offset + ls.offset + (uint64_t)(s.y + y) * ls.rowPitch + s.x,
                              dst->b.store.offset + lt.offset + (uint64_t)(t.y + y) * lt.rowPitch + t.x,
                              s.w });
            }
            const uint64_t srcUvBase = src->b.store.offset + ls.offset + EpiVkNv12UvOffset(ls.rowPitch, sh);
            const uint64_t dstUvBase = dst->b.store.offset + lt.offset + EpiVkNv12UvOffset(lt.rowPitch, th);
            for (UINT y = 0; y < uvH; ++y) {
                c.push_back({ srcUvBase + (uint64_t)(uvSy + y) * ls.rowPitch + uvSx * 2u,
                              dstUvBase + (uint64_t)(uvTy + y) * lt.rowPitch + uvTx * 2u,
                              uvW * 2u });
            }
            d->vk.CmdCopyBuffer(d->cmd, src->b.store.buf, dst->b.store.buf, (uint32_t)c.size(), c.data());
        }
        if (dst->b.img) ImageWritten(dst);
        return;
    }

    const VkImageAspectFlags ds = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (src->b.img && dst->b.img && ((f.aspect & ds) != 0) != ((g.aspect & ds) != 0)) {
        if (CopyThroughBuffer(d, dst, t, src, s)) ImageWritten(dst);
        return;
    }
    if (!prepared) {
        const bool whole = dst != src && dst->mipLevels * dst->arraySize == 1u && !t.x && !t.y && !t.z && t.w == tw && t.h == th && t.d == td;
        if (!PrepareCopy(d, dst, src, whole)) return;
    }
    if (dst->b.img && src->b.img) {
        VkImageCopy ic = {};
        ic.srcSubresource = { f.aspect, s.mip, s.layer, 1 };
        ic.srcOffset = { (int32_t)s.x, (int32_t)s.y, (int32_t)s.z };
        ic.dstSubresource = { g.aspect, t.mip, t.layer, 1 };
        ic.dstOffset = { (int32_t)t.x, (int32_t)t.y, (int32_t)t.z };
        ic.extent = { s.w, s.h, s.d };
        d->vk.CmdCopyImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    } else if (dst->b.img) {
        const VkBufferImageCopy reg = StagingRegion(src, s, dst, t);
        d->vk.CmdCopyBufferToImage(d->cmd, src->b.store.buf, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    } else if (src->b.img) {
        const VkBufferImageCopy reg = StagingRegion(dst, t, src, s);
        d->vk.CmdCopyImageToBuffer(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.store.buf, 1, &reg);
    } else {
        CopyStagingToStaging(d, dst, t, src, s);
    }
    if (dst->b.img) ImageWritten(dst);
}

static void CopyBufferRange(EpiVkDevice* d, EpiVkResource* dst, uint64_t to, EpiVkResource* src, uint64_t from, uint64_t bytes)
{
    const EpiVkStore& s = src->b.store;
    const EpiVkStore& t = dst->b.store;
    if (from >= s.bytes || to >= t.bytes) return;
    bytes = std::min({ bytes, s.bytes - from, t.bytes - to });
    if (bytes == 0 || !PrepareCopy(d, dst, src, false)) return;
    const VkBufferCopy bc = { s.offset + from, t.offset + to, bytes };
    d->vk.CmdCopyBuffer(d->cmd, s.buf, t.buf, 1, &bc);
}

static void APIENTRY VkResourceCopyRegion(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstSub,
                                          UINT dstX, UINT dstY, UINT dstZ, D3D10DDI_HRESOURCE hSrc, UINT srcSub,
                                          const D3D10_DDI_BOX* pSrcBox, UINT /*copyFlags*/)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDst);
    EpiVkResource* src = Res(hSrc);
    if (!dst || !src || d->deviceLost || dst->isBuffer != src->isBuffer || PredicateSkips(d)) return;
    ++d->cntCopies;
    if (!dst->isBuffer) {
        CopySubresource(d, dst, dstSub, dstX, dstY, dstZ, src, srcSub, pSrcBox, false);
    } else if (!pSrcBox) {
        CopyBufferRange(d, dst, dstX, src, 0, src->b.store.bytes);
    } else if (pSrcBox->left >= 0 && pSrcBox->right > pSrcBox->left && pSrcBox->bottom > pSrcBox->top && pSrcBox->back > pSrcBox->front) {
        CopyBufferRange(d, dst, dstX, src, (uint64_t)pSrcBox->left, (uint64_t)(pSrcBox->right - pSrcBox->left));
    }
}

static void APIENTRY VkResourceCopy(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDst);
    EpiVkResource* src = Res(hSrc);
    if (!dst || !src || dst == src || d->deviceLost || dst->isBuffer != src->isBuffer || PredicateSkips(d)) return;
    ++d->cntCopies;
    if (dst->isBuffer) {
        CopyBufferRange(d, dst, 0, src, 0, src->b.store.bytes);
        return;
    }
    if (!PrepareCopy(d, dst, src, true)) return;
    const UINT subs = std::min(dst->mipLevels * dst->arraySize, src->mipLevels * src->arraySize);
    for (UINT i = 0; i < subs && !d->deviceLost; ++i) CopySubresource(d, dst, i, 0, 0, 0, src, i, nullptr, true);
}

static void APIENTRY VkCopyStructureCount(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstOffset, D3D11DDI_HUNORDEREDACCESSVIEW hSrc)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDst);
    const EpiVkView* v = static_cast<EpiVkView*>(hSrc.pDrvPrivate);
    if (!dst || !v || !dst->isBuffer || !v->counter || dstOffset + 4ull > dst->b.store.bytes) return;
    if (!BeginTransfer(d, &dst->b.use, &d->counterUse)) return;
    Touch(d, dst->b, true);
    TouchCounters(d, false);
    const VkBufferCopy bc = { (uint64_t)v->counter * EPI_VK_COUNTER_STRIDE, dst->b.store.offset + dstOffset, 4 };
    d->vk.CmdCopyBuffer(d->cmd, d->counters.buf, dst->b.store.buf, 1, &bc);
}

// ---- Mip generation and resolves ----

static void APIENTRY VkGenMips(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADERRESOURCEVIEW hView)
{
    EpiVkDevice* d = Dev(hDev);
    const EpiVkView* v = static_cast<EpiVkView*>(hView.pDrvPrivate);
    if (!v || !v->res || !v->res->b.img || d->deviceLost || PredicateSkips(d)) return;
    EpiVkResource* r = v->res;
    if (r->isNv12) return;
    const VkFormatFeatureFlags ff = FormatProps(d, r->fmtInfo.vkFmt).optimalTilingFeatures;
    const VkFilter filter = (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    if (!(ff & VK_FORMAT_FEATURE_BLIT_DST_BIT) || !EnsureImage(d, r, false)) return;
    for (UINT m = v->baseMip + 1u; m < v->baseMip + v->mipCount; ++m) {
        if (!BeginTransfer(d, &r->b.use, &r->b.use)) return;
        Touch(d, r->b, true);
        VkImageBlit bl = {};
        bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m - 1u, v->baseLayer, v->layerCount };
        bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, v->baseLayer, v->layerCount };
        bl.srcOffsets[1] = { (int32_t)EpiVkMipDim(r->width, m - 1u), (int32_t)EpiVkMipDim(r->height, m - 1u), (int32_t)MipDepth(r, m - 1u) };
        bl.dstOffsets[1] = { (int32_t)EpiVkMipDim(r->width, m), (int32_t)EpiVkMipDim(r->height, m), (int32_t)MipDepth(r, m) };
        d->vk.CmdBlitImage(d->cmd, r->b.img, VK_IMAGE_LAYOUT_GENERAL, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, filter);
    }
    ImageWritten(r);
}

// Averages the samples in the given format, which matters for sRGB views of typeless textures.
static bool ResolveImage(EpiVkDevice* d, EpiVkResource* dst, UINT dstSub, EpiVkResource* src, UINT srcSub, DXGI_FORMAT format)
{
    const UINT dm = dstSub % dst->mipLevels, dl = dstSub / dst->mipLevels;
    const UINT sm = srcSub % src->mipLevels, sl = srcSub / src->mipLevels;
    const VkExtent2D size = { std::min(EpiVkMipDim(src->width, sm), EpiVkMipDim(dst->width, dm)),
                              std::min(EpiVkMipDim(src->height, sm), EpiVkMipDim(dst->height, dm)) };
    const bool whole = dst->mipLevels * dst->arraySize == 1u && size.width == dst->width && size.height == dst->height;
    if (!PrepareCopy(d, dst, src, whole)) return false;
    const VkFormat f = format == DXGI_FORMAT_UNKNOWN ? src->fmtInfo.vkFmt : EpiVkGetFormatInfo(format).vkFmt;
    if (src->fmtInfo.aspect != VK_IMAGE_ASPECT_COLOR_BIT || dst->fmtInfo.aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
        EpiVkLog("Resolve of format %u is not supported", (UINT)src->format);
        return false;
    }
    if (f == src->fmtInfo.vkFmt && f == dst->fmtInfo.vkFmt) {
        VkImageResolve ir = {};
        ir.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, sm, sl, 1 };
        ir.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dm, dl, 1 };
        ir.extent = { size.width, size.height, 1 };
        d->vk.CmdResolveImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &ir);
    } else {
        VkImageView from = CreateTargetView(d, src->b.img, f, sm, sl), to = CreateTargetView(d, dst->b.img, f, dm, dl);
        if (from && to) {
            VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            att.imageView = from;
            att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            att.resolveMode = EpiVkNumericKind(f) == EpiVkNumeric::Float ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            att.resolveImageView = to;
            att.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
            ri.renderArea.extent = size;
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &att;
            d->vk.CmdBeginRendering(d->cmd, &ri);
            d->vk.CmdEndRendering(d->cmd);
        }
        Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, from);
        Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, to);
    }
    ImageWritten(dst);
    return true;
}

static void APIENTRY VkResourceResolveSubresource(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstSub,
                                                  D3D10DDI_HRESOURCE hSrc, UINT srcSub, DXGI_FORMAT format)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDst);
    EpiVkResource* src = Res(hSrc);
    if (!dst || !src || !dst->b.img || !src->b.img || dst->isNv12 || src->isNv12 || d->deviceLost || PredicateSkips(d)) return;
    ++d->cntCopies;
    (void)ResolveImage(d, dst, dstSub, src, srcSub, format);
}
