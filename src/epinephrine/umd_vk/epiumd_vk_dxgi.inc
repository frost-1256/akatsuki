// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - flush, presents and the other DXGI functions.
// Part of epiumd_vk_dev.cpp.

static BOOL APIENTRY VkFlush(D3D10DDI_HDEVICE hDev, UINT /*contextType*/, UINT /*flags*/)
{
    EpiVkDevice* d = Dev(hDev);
    ReapCompletedSlots(d);
    EpiVkFlushPlan plan = {};
    for (const EpiVkResource* r : d->kmdResources) {
        const bool shared = r->b.kmdOpened || (r->miscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
        const EpiVkFlushSurface s = { shared, r->b.imgDirtyToKmd, r->b.kmdBuf != VK_NULL_HANDLE, r->b.lastUse, r->b.stampSerial };
        EpiVkPlanFlushStep(plan, s, d->completed);
        if (plan.action == EpiVkFlushAction::PublishAndWait) break;
    }
    if (plan.action == EpiVkFlushAction::PublishAndWait) {
        (void)PublishAndSubmit(d, "flush");
    } else {
        (void)SubmitAsync(d, "flush");
        if (plan.action == EpiVkFlushAction::WaitSharedSerial && !d->deviceLost) {
            EnsureSerialDone(d, plan.waitSerial, "flush");
        }
        // Unstamped shared surfaces may be written externally (GDI/WARP) between flushes; mark dirty so the next
        // read refreshes them without forcing a GPU wait when idle.
        for (EpiVkResource* r : d->kmdResources) {
            const bool shared = r->b.kmdOpened || (r->miscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
            if (shared && !HasStamp(r->b)) r->b.kmdDirtyToImg = true;
        }
    }
    return !d->deviceLost;
}

// ---- Blits ----

struct EpiVkBlit {
    EpiVkResource* dst;
    UINT dstSub;
    RECT dstRect;
    EpiVkResource* src;
    UINT srcSub;
    RECT srcRect;
};

static HRESULT BlitTexture(EpiVkDevice* d, const EpiVkBlit& b)
{
    EpiVkResource* const dst = b.dst;
    EpiVkResource* const src = b.src;
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (!dst || !src || !dst->b.img || !src->b.img || dst->samples > 1u) return E_INVALIDARG;
    const LONG sw = b.srcRect.right - b.srcRect.left, sh = b.srcRect.bottom - b.srcRect.top;
    const LONG dw = b.dstRect.right - b.dstRect.left, dh = b.dstRect.bottom - b.dstRect.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return S_OK;
    if (src->isNv12 || dst->isNv12) {
        if (!src->isNv12 || !dst->isNv12 || sw != dw || sh != dh) return DXGI_DDI_ERR_UNSUPPORTED;
        const UINT dm = b.dstSub % dst->mipLevels, dl = b.dstSub / dst->mipLevels;
        const UINT sm = b.srcSub % src->mipLevels, sl = b.srcSub / src->mipLevels;
        const bool whole = dst != src && dst->mipLevels * dst->arraySize == 1u && b.dstRect.left == 0 && b.dstRect.top == 0 &&
                           (UINT)dw == dst->width && (UINT)dh == dst->height;
        if (!PrepareCopy(d, dst, src, whole)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
        const VkImageSubresourceLayers ss = { VK_IMAGE_ASPECT_COLOR_BIT, sm, sl, 1 }, ds = { VK_IMAGE_ASPECT_COLOR_BIT, dm, dl, 1 };
        const VkImageCopy yc = { ss, { b.srcRect.left, b.srcRect.top, 0 }, ds, { b.dstRect.left, b.dstRect.top, 0 }, { (uint32_t)sw, (uint32_t)sh, 1 } };
        const VkImageCopy uvc = { ss, { b.srcRect.left / 2, b.srcRect.top / 2, 0 }, ds, { b.dstRect.left / 2, b.dstRect.top / 2, 0 },
                                  { EpiVkNv12UvDim((uint32_t)sw), EpiVkNv12UvDim((uint32_t)sh), 1 } };
        d->vk.CmdCopyImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &yc);
        d->vk.CmdCopyImage(d->cmd, src->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, dst->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &uvc);
        ImageWritten(dst);
        ++d->cntCopies;
        return S_OK;
    }
    const UINT dm = b.dstSub % dst->mipLevels, dl = b.dstSub / dst->mipLevels;
    const UINT sm = b.srcSub % src->mipLevels, sl = b.srcSub / src->mipLevels;
    const bool sameSize = sw == dw && sh == dh;
    const bool sameBytes = EpiVkWithoutSrgb(src->fmtInfo.vkFmt) == EpiVkWithoutSrgb(dst->fmtInfo.vkFmt);
    if (src->samples > 1u && (!sameSize || !sameBytes)) return DXGI_DDI_ERR_UNSUPPORTED;
    const bool whole = dst != src && dst->mipLevels * dst->arraySize == 1u && b.dstRect.left == 0 && b.dstRect.top == 0 &&
                       (UINT)dw == dst->width && (UINT)dh == dst->height;
    if (!PrepareCopy(d, dst, src, whole)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;

    const VkImageSubresourceLayers ss = { VK_IMAGE_ASPECT_COLOR_BIT, sm, sl, 1 }, ds = { VK_IMAGE_ASPECT_COLOR_BIT, dm, dl, 1 };
    const VkOffset3D so = { b.srcRect.left, b.srcRect.top, 0 }, to = { b.dstRect.left, b.dstRect.top, 0 };
    if (src->samples > 1u) {
        const VkImageResolve r = { ss, so, ds, to, { (uint32_t)sw, (uint32_t)sh, 1 } };
        d->vk.CmdResolveImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else if (sameSize && sameBytes) {
        const VkImageCopy c = { ss, so, ds, to, { (uint32_t)sw, (uint32_t)sh, 1 } };
        d->vk.CmdCopyImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit r = {};
        r.srcSubresource = ss;
        r.srcOffsets[0] = so;
        r.srcOffsets[1] = { b.srcRect.right, b.srcRect.bottom, 1 };
        r.dstSubresource = ds;
        r.dstOffsets[0] = to;
        r.dstOffsets[1] = { b.dstRect.right, b.dstRect.bottom, 1 };
        d->vk.CmdBlitImage(d->cmd, src->b.img, VK_IMAGE_LAYOUT_GENERAL, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r,
                           sameSize ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    ImageWritten(dst);
    ++d->cntCopies;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiBlt(DXGI_DDI_ARG_BLT* p)
{
    EpiVkResource* dst = ResX(p->hDstResource);
    EpiVkResource* src = ResX(p->hSrcResource);
    if (!dst || !src) return E_INVALIDARG;
    const UINT sm = p->SrcSubresource % src->mipLevels;
    const EpiVkBlit b = { dst, p->DstSubresource, { (LONG)p->DstLeft, (LONG)p->DstTop, (LONG)p->DstRight, (LONG)p->DstBottom },
                          src, p->SrcSubresource, { 0, 0, (LONG)EpiVkMipDim(src->width, sm), (LONG)EpiVkMipDim(src->height, sm) } };
    const HRESULT hr = BlitTexture(DevX(p->hDevice), b);
    if (SUCCEEDED(hr) && p->Flags.Present) dst->b.blitted = true;
    return hr;
}

static HRESULT APIENTRY VkDxgiBlt1(DXGI_DDI_ARG_BLT1* p)
{
    EpiVkResource* dst = ResX(p->hDstResource);
    const EpiVkBlit b = { dst, p->DstSubresource, { (LONG)p->DstLeft, (LONG)p->DstTop, (LONG)p->DstRight, (LONG)p->DstBottom },
                          ResX(p->hSrcResource), p->SrcSubresource, { (LONG)p->SrcLeft, (LONG)p->SrcTop, (LONG)p->SrcRight, (LONG)p->SrcBottom } };
    const HRESULT hr = BlitTexture(DevX(p->hDevice), b);
    if (SUCCEEDED(hr) && p->Flags.Present) dst->b.blitted = true;
    return hr;
}

// ---- Presents ----

// Image that holds the frame in the format of the redirection surface
static bool ReserveBltImage(EpiVkDevice* d, VkFormat format, UINT width, UINT height)
{
    if (d->bltImg && d->bltImgFmt == format && d->bltImgW >= width && d->bltImgH >= height) return true;
    Discard(d, VK_OBJECT_TYPE_IMAGE, d->bltImg);
    DiscardSubAlloc(d, d->bltImgAlloc);
    d->bltImgUse = EpiVkUse();
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = { width, height, 1 };
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult vr = d->vk.CreateImage(d->dev, &ci, nullptr, &d->bltImg);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetImageMemoryRequirements(d->dev, d->bltImg, &mr);
        const uint32_t memType = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        d->bltImgAlloc = AllocSubAlloc(d, mr, memType, EpiVkMemClass::OptimalImage, /*hostMap=*/false);
        if (!d->bltImgAlloc.Valid()) {
            vr = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        } else {
            vr = d->vk.BindImageMemory(d->dev, d->bltImg, reinterpret_cast<VkDeviceMemory>(d->bltImgAlloc.memHandle), d->bltImgAlloc.offset);
        }
    }
    if (vr != VK_SUCCESS) {
        EpiVkLog("no image for presents %ux%u vk=%u -> %d", width, height, (UINT)format, (int)vr);
        Discard(d, VK_OBJECT_TYPE_IMAGE, d->bltImg);
        DiscardSubAlloc(d, d->bltImgAlloc);
        return false;
    }
    d->bltImgFmt = format;
    d->bltImgW = width;
    d->bltImgH = height;
    return true;
}

// Records the copy of the back buffer on its way into the redirection surface of the window. Returns whether the CPU
// has to finish it with CopyToRedirection after the submit.
static bool RecordPresentCopy(EpiVkDevice* d, EpiVkResource* dst, EpiVkResource* src, const EpiVkBltPlacement& p)
{
    EpiVkResBody& s = src->b;
    EpiVkResBody& t = dst->b;
    const UINT pitch = EpiVkLinearPitch(p.width * 4u, 4u);
    if (!t.kmdBuf && !StoreReserve(d, d->bltStore, (uint64_t)pitch * p.height, 256u)) return false;
    if (!EnsureImage(d, src, false)) return false;

    VkImage img = s.img;
    EpiVkUse* use = &s.use;
    if (EpiVkWithoutSrgb(src->fmtInfo.vkFmt) != EpiVkWithoutSrgb(dst->fmtInfo.vkFmt)) {
        // Linear light (FP16) and sRGB back buffers have to come out with the sRGB curve, the others unchanged.
        const bool curve = src->fmtInfo.isSrgb || src->fmtInfo.vkFmt == VK_FORMAT_R16G16B16A16_SFLOAT;
        const VkFormat f = EpiVkWithoutSrgb(dst->fmtInfo.vkFmt);
        if (!ReserveBltImage(d, curve ? EpiVkWithSrgb(f) : f, p.width, p.height)) return false;
        if (!BeginTransfer(d, &d->bltImgUse, &s.use)) return false;
        Touch(d, s, false);
        VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = d->bltImg;
        ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        VkImageBlit r = {};
        r.srcSubresource = r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.srcOffsets[1] = r.dstOffsets[1] = { (int32_t)p.width, (int32_t)p.height, 1 };
        d->vk.CmdBlitImage(d->cmd, s.img, VK_IMAGE_LAYOUT_GENERAL, d->bltImg, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
        img = d->bltImg;
        use = &d->bltImgUse;
    }

    if (t.kmdBuf) EnsureKmdSurfacesResident(d);
    if (!BeginTransfer(d, t.kmdBuf ? &t.kmdUse : nullptr, use)) return false;
    Touch(d, s, false);
    if (t.kmdBuf) Touch(d, t, true);
    VkBufferImageCopy reg = {};
    reg.bufferOffset = t.kmdBuf ? (uint64_t)p.y * t.kmdPitch + (uint64_t)p.x * 4u : d->bltStore.offset;
    reg.bufferRowLength = (t.kmdBuf ? t.kmdPitch : pitch) / 4u;
    reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    reg.imageExtent = { p.width, p.height, 1 };
    d->vk.CmdCopyImageToBuffer(d->cmd, img, VK_IMAGE_LAYOUT_GENERAL, t.kmdBuf ? t.kmdBuf : d->bltStore.buf, 1, &reg);
    if (t.kmdBuf) { StampSurface(d, t); return false; }
    StoreMarkUse(d->bltStore, d->serial);
    return true;
}

static HRESULT PresentOne(EpiVkDevice* d, EpiVkResource* src, EpiVkResource* dst, void* dxgiCtx, UINT flags, UINT dirtyRects)
{
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (!src || !src->b.hAlloc || !d->hContext) return E_INVALIDARG;

    // A window without flip model: DXGI hands over its redirection surface, which DWM reads at any time. The copy into
    // it happens in one piece after the GPU is done, and the trailer keeps DWM from reading in the middle of it.
    const bool copy = dst && dst != src && dst->b.hAlloc && !dst->b.blitted && src->b.img && src->samples == 1u &&
                      !src->isNv12 && !dst->isNv12 && dst->fmtInfo.blockBytes == 4u && src->fmtInfo.blockW == 1u;
    EpiVkBltPlacement area = {};
    bool byCpu = false;
    if (copy) {
        area = EpiVkPlaceClientArea(src->width, src->height, dst->width, dst->height);
        byCpu = RecordPresentCopy(d, dst, src, area);
    }
    const UINT published = PublishAndSubmit(d, "present");
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (byCpu && dst->b.kmdMap) {
        WriteSurface(dst->b, area.x, area.y, 4u, d->bltStore.map, EpiVkLinearPitch(area.width * 4u, 4u), area.width * 4u, area.height);
    }
    if (dst) {
        if (copy) dst->b.kmdDirtyToImg = true;
        dst->b.blitted = false;
    }

    DXGIDDICB_PRESENT p = {};
    p.hSrcAllocation = src->b.hAlloc;
    p.hDstAllocation = dst ? dst->b.hAlloc : 0u;
    p.pDXGIContext = dxgiCtx;
    p.hContext = d->hContext;
    const HRESULT hr = d->dxgi->pfnPresentCb(d->hRtDevice.handle, &p);
    if (SUCCEEDED(hr) && !d->kmdResidencyDirty) d->kmdLastResumeTick = GetTickCount64();
    const LONG n = ++d->cntPresents;
    if (FAILED(hr)) {
        EpiVkLog("Present #%ld src=0x%X dst=0x%X fl=0x%X dr=%u pub=%u cpu=%d draws=%ld disp=%ld clears=%ld copies=%ld passes=%ld submits=%ld -> 0x%08X",
                 n, src->b.hAlloc, p.hDstAllocation, flags, dirtyRects, published, (int)byCpu, d->cntDraws, d->cntDispatches, d->cntClears,
                 d->cntCopies, d->cntPasses, d->cntSubmits, (UINT)hr);
    } else if (n <= 8 || (n % 300) == 0) {
        EpiVkLogVerbose("Present #%ld src=0x%X dst=0x%X fl=0x%X dr=%u pub=%u cpu=%d draws=%ld disp=%ld clears=%ld copies=%ld passes=%ld submits=%ld -> 0x%08X",
                 n, src->b.hAlloc, p.hDstAllocation, flags, dirtyRects, published, (int)byCpu, d->cntDraws, d->cntDispatches, d->cntClears,
                 d->cntCopies, d->cntPasses, d->cntSubmits, (UINT)hr);
    }
    return hr;
}

static HRESULT APIENTRY VkDxgiPresent(DXGI_DDI_ARG_PRESENT* p)
{
    return PresentOne(DevX(p->hDevice), ResX(p->hSurfaceToPresent), ResX(p->hDstResource), p->pDXGIContext, p->Flags.Value, 0);
}

static HRESULT APIENTRY VkDxgiPresent1(DXGI_DDI_ARG_PRESENT1* p)
{
    p->BackBufferMultiplicity = 1;
    if (p->SurfacesToPresent == 0) return S_OK;
    return PresentOne(DevX(p->hDevice), ResX(p->phSurfacesToPresent[0].hSurface), ResX(p->hDstResource), p->pDXGIContext,
                      p->Flags.Value, p->DirtyRects);
}

// ---- Other DXGI functions ----

static HRESULT APIENTRY VkDxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* p)
{
    EpiVkDevice* d = DevX(p->hDevice);
    EpiVkResource* r = ResX(p->hResource);
    if (!r || !r->b.hAlloc) return E_INVALIDARG;
    D3DDDICB_SETDISPLAYMODE a = {};
    a.hPrimaryAllocation = r->b.hAlloc;
    const HRESULT hr = d->kt->pfnSetDisplayModeCb(d->hRtDevice.handle, &a);
    if (FAILED(hr)) EpiVkLog("SetDisplayMode hAlloc=0x%X -> 0x%08X", a.hPrimaryAllocation, (UINT)hr);
    else EpiVkLogVerbose("SetDisplayMode hAlloc=0x%X -> 0x%08X", a.hPrimaryAllocation, (UINT)hr);
    return hr;
}

static HRESULT APIENTRY VkDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES* p)
{
    if (p->Resources < 2) return S_OK;
    EpiVkDevice* d = DevX(p->hDevice);
    EndRendering(d);
    for (UINT i = 0; i + 1u < p->Resources; ++i) std::swap(ResX(p->pResources[i])->b, ResX(p->pResources[i + 1u])->b);
    d->dirty |= EpiVkDirtyPipeline | EpiVkDirtyBindings | EpiVkDirtyCompute;   // the views refer to other images now
    return S_OK;
}

static HRESULT APIENTRY VkDxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE* p)
{
    EpiVkDevice* d = DevX(p->hDevice);
    (void)PublishAndSubmit(d, "resolve shared");
    return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : S_OK;
}

static HRESULT APIENTRY VkDxgiQueryResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY* p)
{
    for (UINT i = 0; i < p->Resources; ++i) p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiOfferResources(DXGI_DDI_ARG_OFFERRESOURCES* p)
{
    if (p && p->hDevice) DevX(p->hDevice)->kmdResidencyDirty = true;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES* p)
{
    if (p && p->hDevice) DevX(p->hDevice)->kmdResidencyDirty = true;
    for (UINT i = 0; p && p->pDiscarded && i < p->Resources; ++i) p->pDiscarded[i] = FALSE;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiTrimResidencySet(DXGI_DDI_ARG_TRIMRESIDENCYSET* p)
{
    if (p && p->hDevice) DevX(p->hDevice)->kmdResidencyDirty = true;
    return S_OK;
}
