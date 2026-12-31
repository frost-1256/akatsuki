// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - views, render passes, clears.
// Part of epiumd_vk_dev.cpp.

// ---- Vulkan views ----

static VkImageView NewImageView(EpiVkDevice* d, VkImage img, VkImageViewType type, VkFormat format, const VkComponentMapping& swizzle,
                                const VkImageSubresourceRange& range, VkImageUsageFlags usage)
{
    // Views in another format than the image support less than all of the image's usages.
    VkImageViewUsageCreateInfo ui = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    ui.usage = usage;
    VkImageViewCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ci.pNext = &ui;
    ci.image = img;
    ci.viewType = type;
    ci.format = format;
    ci.components = swizzle;
    ci.subresourceRange = range;
    VkImageView v = VK_NULL_HANDLE;
    const VkResult vr = d->vk.CreateImageView(d->dev, &ci, nullptr, &v);
    if (vr != VK_SUCCESS) {
        EpiVkLog("vkCreateImageView type=%u vk=%u usage=0x%X mip=%u+%u layer=%u+%u -> %d", (UINT)type, (UINT)format, (UINT)usage,
                 range.baseMipLevel, range.levelCount, range.baseArrayLayer, range.layerCount, (int)vr);
        return VK_NULL_HANDLE;
    }
    return v;
}

// One layer of one mip level as a render target
static VkImageView CreateTargetView(EpiVkDevice* d, VkImage img, VkFormat format, UINT mip, UINT layer)
{
    return NewImageView(d, img, VK_IMAGE_VIEW_TYPE_2D, format, {}, { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, layer, 1 },
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
}

// Vulkan view of a texture. RotateResourceIdentities can change the image behind a D3D view.
static VkImageView ImageView(EpiVkDevice* d, EpiVkView* v)
{
    const VkImage img = v->res ? (v->isNv12Uv ? v->res->b.nv12UvImg : v->res->b.img) : VK_NULL_HANDLE;
    if (v->viewedImg == img) return v->imgView;
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, v->imgView);
    v->viewedImg = img;
    if (img == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    const bool target = v->kind == EpiVkViewKind::Rtv || v->kind == EpiVkViewKind::Dsv;
    const bool arr = v->layerCount > 1u;
    VkImageSubresourceRange range = { v->fmtInfo.aspect, v->baseMip, v->mipCount, v->baseLayer, v->layerCount };
    VkImageViewType type = arr ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (v->dim == D3D10DDIRESOURCE_TEXTURE1D) {
        type = arr ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    } else if (v->dim == D3D10DDIRESOURCE_TEXTURE3D && !target) {
        type = VK_IMAGE_VIEW_TYPE_3D;
        range.baseArrayLayer = 0;
        range.layerCount = 1;
    } else if (v->dim == D3D10DDIRESOURCE_TEXTURECUBE && v->kind == EpiVkViewKind::Srv) {
        type = v->layerCount > 6u ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    }
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    VkComponentMapping swizzle = {};
    switch (v->kind) {
    case EpiVkViewKind::Srv:
        swizzle = v->fmtInfo.swizzle;
        // Shaders read one aspect at a time.
        if (range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        break;
    case EpiVkViewKind::Rtv: usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; break;
    case EpiVkViewKind::Dsv: usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; break;
    case EpiVkViewKind::Uav: usage = VK_IMAGE_USAGE_STORAGE_BIT; break;
    }
    v->imgView = NewImageView(d, img, type, v->fmtInfo.vkFmt, swizzle, range, usage);
    return v->imgView;
}

// Bytes of the buffer that the view covers, relative to the start of its contents
static EpiVkByteRange ViewRange(const EpiVkView* v)
{
    return EpiVkViewRange(v->firstElement, v->elements, v->elementBytes, v->res->b.store.bytes);
}

// Texel buffer view of the current slice of a typed buffer
static VkBufferView BufferView(EpiVkDevice* d, EpiVkView* v)
{
    const EpiVkStore& st = v->res->b.store;
    if (v->viewedBuf == st.buf && v->viewedOffset == st.offset) return v->bufView;
    Discard(d, VK_OBJECT_TYPE_BUFFER_VIEW, v->bufView);
    v->viewedBuf = st.buf;
    v->viewedOffset = st.offset;
    const EpiVkByteRange r = ViewRange(v);
    if (r.bytes == 0 || v->fmtInfo.vkFmt == VK_FORMAT_UNDEFINED) return VK_NULL_HANDLE;
    VkBufferViewCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
    ci.buffer = st.buf;
    ci.format = v->fmtInfo.vkFmt;
    ci.offset = st.offset + r.offset;
    ci.range = r.bytes / v->elementBytes * v->elementBytes;
    if (d->vk.CreateBufferView(d->dev, &ci, nullptr, &v->bufView) != VK_SUCCESS) {
        EpiVkLog("vkCreateBufferView fmt=%u vk=%u failed", (UINT)v->format, (UINT)ci.format);
        v->bufView = VK_NULL_HANDLE;
    }
    return v->bufView;
}

// ---- D3D views ----

static SIZE_T APIENTRY VkCalcPrivateSrvSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW*) { return sizeof(EpiVkView); }
static SIZE_T APIENTRY VkCalcPrivateRtvSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW*) { return sizeof(EpiVkView); }
static SIZE_T APIENTRY VkCalcPrivateDsvSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW*) { return sizeof(EpiVkView); }
static SIZE_T APIENTRY VkCalcPrivateUavSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW*) { return sizeof(EpiVkView); }

static EpiVkView* InitView(void* mem, EpiVkViewKind kind, D3D10DDI_HRESOURCE hRes, DXGI_FORMAT format, D3D10DDIRESOURCE_TYPE dim)
{
    EpiVkView* v = new (mem) EpiVkView();
    v->kind = kind;
    v->res = Res(hRes);
    v->dim = dim;
    v->format = format;
    if (v->res && v->res->isNv12) {
        if (format == DXGI_FORMAT_UNKNOWN || format == DXGI_FORMAT_NV12) v->format = DXGI_FORMAT_R8_UNORM;
        v->isNv12Uv = (v->format == DXGI_FORMAT_R8G8_UNORM || v->format == DXGI_FORMAT_R8G8_UINT ||
                       v->format == DXGI_FORMAT_R8G8_SNORM || v->format == DXGI_FORMAT_R8G8_SINT ||
                       v->format == DXGI_FORMAT_R8G8_TYPELESS);
        v->fmtInfo = EpiVkGetFormatInfo(v->format);
        return v;
    }
    if (format == DXGI_FORMAT_UNKNOWN && v->res && !v->res->isBuffer) v->format = v->res->format;
    v->fmtInfo = EpiVkGetFormatInfo(v->format);
    if (v->res && !v->res->isBuffer) v->fmtInfo = EpiVkViewFormat(v->format, v->res->fmtInfo);
    return v;
}

static void SetRange(EpiVkView* v, UINT mip, UINT mips, UINT layer, UINT layers)
{
    if (!v->res) return;
    v->baseMip = std::min(mip, v->res->mipLevels - 1u);
    v->mipCount = std::max(1u, std::min(mips, v->res->mipLevels - v->baseMip));
    const UINT all = v->dim == D3D10DDIRESOURCE_TEXTURE3D ? MipDepth(v->res, v->baseMip) : v->res->arraySize;
    v->baseLayer = std::min(layer, all - 1u);
    v->layerCount = std::max(1u, std::min(layers, all - v->baseLayer));
}

static void SetBufferRange(EpiVkView* v, UINT first, UINT count, bool raw)
{
    v->raw = raw;
    v->structured = !raw && v->format == DXGI_FORMAT_UNKNOWN;
    v->firstElement = first;
    v->elements = count;
    v->elementBytes = EpiVkViewElementBytes(raw, v->structured, v->res ? v->res->byteStride : 0u, v->fmtInfo.blockBytes);
}

static void APIENTRY VkCreateSrv(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW* c,
                                 D3D10DDI_HSHADERRESOURCEVIEW hView, D3D10DDI_HRTSHADERRESOURCEVIEW)
{
    EpiVkView* v = InitView(hView.pDrvPrivate, EpiVkViewKind::Srv, c->hDrvResource, c->Format, c->ResourceDimension);
    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
        SetBufferRange(v, c->Buffer.FirstElement, c->Buffer.NumElements, false);
        break;
    case D3D11DDIRESOURCE_BUFFEREX:
        SetBufferRange(v, c->BufferEx.FirstElement, c->BufferEx.NumElements, (c->BufferEx.Flags & D3D11_DDI_BUFFEREX_SRV_FLAG_RAW) != 0);
        break;
    case D3D10DDIRESOURCE_TEXTURE1D:
        SetRange(v, c->Tex1D.MostDetailedMip, c->Tex1D.MipLevels, c->Tex1D.FirstArraySlice, c->Tex1D.ArraySize);
        break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        SetRange(v, c->Tex3D.MostDetailedMip, c->Tex3D.MipLevels, 0, 1);
        break;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        SetRange(v, c->TexCube.MostDetailedMip, c->TexCube.MipLevels, c->TexCube.First2DArrayFace, 6u * std::max(1u, std::min(c->TexCube.NumCubes, 1024u)));
        break;
    default:
        SetRange(v, c->Tex2D.MostDetailedMip, c->Tex2D.MipLevels, c->Tex2D.FirstArraySlice, c->Tex2D.ArraySize);
        break;
    }
}

static void APIENTRY VkCreateRtv(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW* c,
                                 D3D10DDI_HRENDERTARGETVIEW hView, D3D10DDI_HRTRENDERTARGETVIEW)
{
    EpiVkView* v = InitView(hView.pDrvPrivate, EpiVkViewKind::Rtv, c->hDrvResource, c->Format, c->ResourceDimension);
    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:    EpiVkLog("render target views of buffers are not supported"); v->res = nullptr; break;
    case D3D10DDIRESOURCE_TEXTURE1D: SetRange(v, c->Tex1D.MipSlice, 1, c->Tex1D.FirstArraySlice, c->Tex1D.ArraySize); break;
    case D3D10DDIRESOURCE_TEXTURE3D: SetRange(v, c->Tex3D.MipSlice, 1, c->Tex3D.FirstW, c->Tex3D.WSize); break;
    case D3D10DDIRESOURCE_TEXTURECUBE: SetRange(v, c->TexCube.MipSlice, 1, c->TexCube.FirstArraySlice, c->TexCube.ArraySize); break;
    default:                         SetRange(v, c->Tex2D.MipSlice, 1, c->Tex2D.FirstArraySlice, c->Tex2D.ArraySize); break;
    }
}

static void APIENTRY VkCreateDsv(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW* c,
                                 D3D10DDI_HDEPTHSTENCILVIEW hView, D3D10DDI_HRTDEPTHSTENCILVIEW)
{
    EpiVkView* v = InitView(hView.pDrvPrivate, EpiVkViewKind::Dsv, c->hDrvResource, c->Format, c->ResourceDimension);
    v->readOnlyDepth = (c->Flags & D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH) != 0;
    v->readOnlyStencil = (c->Flags & D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL) != 0;
    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_TEXTURE1D:   SetRange(v, c->Tex1D.MipSlice, 1, c->Tex1D.FirstArraySlice, c->Tex1D.ArraySize); break;
    case D3D10DDIRESOURCE_TEXTURECUBE: SetRange(v, c->TexCube.MipSlice, 1, c->TexCube.FirstArraySlice, c->TexCube.ArraySize); break;
    default:                           SetRange(v, c->Tex2D.MipSlice, 1, c->Tex2D.FirstArraySlice, c->Tex2D.ArraySize); break;
    }
}

static void APIENTRY VkCreateUav(D3D10DDI_HDEVICE hDev, const D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW* c,
                                 D3D11DDI_HUNORDEREDACCESSVIEW hView, D3D11DDI_HRTUNORDEREDACCESSVIEW)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = InitView(hView.pDrvPrivate, EpiVkViewKind::Uav, c->hDrvResource, c->Format, c->ResourceDimension);
    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
    case D3D11DDIRESOURCE_BUFFEREX:
        SetBufferRange(v, c->Buffer.FirstElement, c->Buffer.NumElements, (c->Buffer.Flags & D3D11_DDI_BUFFER_UAV_FLAG_RAW) != 0);
        if (c->Buffer.Flags & (D3D11_DDI_BUFFER_UAV_FLAG_APPEND | D3D11_DDI_BUFFER_UAV_FLAG_COUNTER)) {
            v->counter = AllocCounter(d);
            if (v->counter) SetCounter(d, v->counter, 0);
        }
        break;
    case D3D10DDIRESOURCE_TEXTURE1D: SetRange(v, c->Tex1D.MipSlice, 1, c->Tex1D.FirstArraySlice, c->Tex1D.ArraySize); break;
    case D3D10DDIRESOURCE_TEXTURE3D: SetRange(v, c->Tex3D.MipSlice, 1, c->Tex3D.FirstW, c->Tex3D.WSize); break;
    default:                         SetRange(v, c->Tex2D.MipSlice, 1, c->Tex2D.FirstArraySlice, c->Tex2D.ArraySize); break;
    }
}

static void DestroyView(EpiVkDevice* d, EpiVkView* v)
{
    if (!v) return;
    // The runtime has unbound the view before.
    for (EpiVkStageBind& s : d->stage) std::replace(std::begin(s.srv), std::end(s.srv), v, (EpiVkView*)nullptr);
    std::replace(std::begin(d->omUav), std::end(d->omUav), v, (EpiVkView*)nullptr);
    std::replace(std::begin(d->csUav), std::end(d->csUav), v, (EpiVkView*)nullptr);
    if (d->dsv == v || std::find(std::begin(d->rtv), std::end(d->rtv), v) != std::end(d->rtv)) {
        EndRendering(d);
        std::replace(std::begin(d->rtv), std::end(d->rtv), v, (EpiVkView*)nullptr);
        if (d->dsv == v) d->dsv = nullptr;
        d->dirty |= EpiVkDirtyPipeline;
    }
    if (v->counter) d->freeCounters.push_back(v->counter);
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, v->imgView);
    Discard(d, VK_OBJECT_TYPE_BUFFER_VIEW, v->bufView);
    v->~EpiVkView();
}
static void APIENTRY VkDestroySrv(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADERRESOURCEVIEW h)  { DestroyView(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }
static void APIENTRY VkDestroyRtv(D3D10DDI_HDEVICE hDev, D3D10DDI_HRENDERTARGETVIEW h)    { DestroyView(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }
static void APIENTRY VkDestroyDsv(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILVIEW h)    { DestroyView(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }
static void APIENTRY VkDestroyUav(D3D10DDI_HDEVICE hDev, D3D11DDI_HUNORDEREDACCESSVIEW h) { DestroyView(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }

// ---- Render passes ----

struct EpiVkTargets {
    EpiVkView* const* rtv;
    UINT count;
    EpiVkView* dsv;
};

// A clear at the start of a pass
struct EpiVkClear {
    const EpiVkView* view;
    VkImageAspectFlags aspects;
    VkClearValue value;
};

static EpiVkTargets BoundTargets(const EpiVkDevice* d) { return { d->rtv, d->rtvCount, d->dsv }; }

static bool HasImage(const EpiVkView* v)
{
    return v && v->res && (v->isNv12Uv ? v->res->b.nv12UvImg : v->res->b.img);
}
static bool DsvWrites(const EpiVkView* v) { return !v->readOnlyDepth || (!v->readOnlyStencil && (v->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT)); }

struct EpiVkPassSize { UINT width, height, layers; };

// The area that all targets have in common; zero without targets.
static EpiVkPassSize PassSize(const EpiVkTargets& t)
{
    EpiVkPassSize s = {};
    for (UINT i = 0; i <= t.count; ++i) {
        const EpiVkView* v = i < t.count ? t.rtv[i] : t.dsv;
        if (!HasImage(v)) continue;
        UINT w = EpiVkMipDim(v->res->width, v->baseMip);
        UINT h = EpiVkMipDim(v->res->height, v->baseMip);
        if (v->isNv12Uv) { w = EpiVkNv12UvDim(w); h = EpiVkNv12UvDim(h); }
        const EpiVkPassSize n = { w, h, v->layerCount };
        if (s.width == 0) { s = n; continue; }
        s = { std::min(s.width, n.width), std::min(s.height, n.height), std::min(s.layers, n.layers) };
    }
    return s;
}

static bool EnsureTargets(EpiVkDevice* d, const EpiVkTargets& t, const EpiVkClear* clear)
{
    for (UINT i = 0; i <= t.count; ++i) {
        const EpiVkView* v = i < t.count ? t.rtv[i] : t.dsv;
        if (!HasImage(v)) continue;
        const EpiVkResource* r = v->res;
        const bool overwrite = clear && clear->view == v && clear->aspects == r->fmtInfo.aspect && r->mipLevels == 1u &&
                               v->layerCount == (r->dim == D3D10DDIRESOURCE_TEXTURE3D ? r->depth : r->arraySize);
        if (!EnsureImage(d, v->res, overwrite)) return false;
    }
    return true;
}

static bool TargetsNeedBarrier(const EpiVkDevice* d, const EpiVkTargets& t)
{
    for (UINT i = 0; i < t.count; ++i) {
        if (HasImage(t.rtv[i]) && EpiVkNeedsBarrier(t.rtv[i]->res->b.use, d->epoch, true)) return true;
    }
    return HasImage(t.dsv) && EpiVkNeedsBarrier(t.dsv->res->b.use, d->epoch, DsvWrites(t.dsv));
}

// Begins a render pass. The images are ready and no barrier is missing. `area` is only used without targets.
static bool StartPass(EpiVkDevice* d, const EpiVkTargets& t, const EpiVkClear* clear, VkExtent2D area, uint8_t msrtssSamples = 0)
{
    if (!EnsureCmd(d)) return false;
    ++d->passId;
    VkRenderingAttachmentInfo color[8] = {};
    for (UINT i = 0; i < t.count; ++i) {
        color[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        EpiVkView* v = t.rtv[i];
        if (!HasImage(v)) continue;
        color[i].imageView = ImageView(d, v);
        color[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (clear && clear->view == v) {
            color[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color[i].clearValue = clear->value;
        }
        Touch(d, v->res->b, true);
        ImageWritten(v->res);
        v->res->b.passId = d->passId;
    }
    VkRenderingAttachmentInfo depth = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO }, stencil;
    if (HasImage(t.dsv)) {
        depth.imageView = ImageView(d, t.dsv);
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (clear && clear->view == t.dsv) depth.clearValue = clear->value;
        Touch(d, t.dsv->res->b, DsvWrites(t.dsv));
        t.dsv->res->b.passId = d->passId;
    }
    stencil = depth;
    if (HasImage(t.dsv)) {
        depth.storeOp = t.dsv->readOnlyDepth ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        stencil.storeOp = t.dsv->readOnlyStencil ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        if (clear && clear->view == t.dsv) {
            if (clear->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            if (clear->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        }
    }

    const EpiVkPassSize s = PassSize(t);
    d->passWidth = s.width ? s.width : area.width;
    d->passHeight = s.width ? s.height : area.height;
    d->passLayers = s.width ? s.layers : 1u;
    d->passMsrtssSamples = msrtssSamples;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    VkMultisampledRenderToSingleSampledInfoEXT msrtss = { VK_STRUCTURE_TYPE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT };
    if (msrtssSamples > 1u) {
        msrtss.multisampledRenderToSingleSampledEnable = VK_TRUE;
        msrtss.rasterizationSamples = (VkSampleCountFlagBits)msrtssSamples;
        ri.pNext = &msrtss;
    }
    ri.renderArea.extent = { d->passWidth, d->passHeight };
    ri.layerCount = d->passLayers;
    ri.colorAttachmentCount = t.count;
    ri.pColorAttachments = color;
    if (HasImage(t.dsv)) {
        if (t.dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ri.pDepthAttachment = &depth;
        if (t.dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ri.pStencilAttachment = &stencil;
    }
    d->vk.CmdBeginRendering(d->cmd, &ri);
    d->inRendering = true;
    ++d->cntPasses;
    OpenSegment(d, EpiVkQcOcclusion);
    return true;
}

// ---- Clears ----

static void ClearRects(EpiVkDevice* d, const EpiVkClear& c, UINT attachment, const D3D10_DDI_RECT* rects, UINT numRects)
{
    const VkClearAttachment ca = { c.aspects, attachment, c.value };
    const LONG w = (LONG)d->passWidth, h = (LONG)d->passHeight;
    if (numRects == 0) {
        const VkClearRect all = { { { 0, 0 }, { d->passWidth, d->passHeight } }, 0, d->passLayers };
        d->vk.CmdClearAttachments(d->cmd, 1, &ca, 1, &all);
        return;
    }
    for (UINT i = 0; i < numRects; ++i) {
        const LONG l = std::max<LONG>(0, rects[i].left), t = std::max<LONG>(0, rects[i].top);
        const LONG r = std::min<LONG>(w, rects[i].right), b = std::min<LONG>(h, rects[i].bottom);
        if (r <= l || b <= t) continue;
        const VkClearRect cr = { { { l, t }, { (uint32_t)(r - l), (uint32_t)(b - t) } }, 0, d->passLayers };
        d->vk.CmdClearAttachments(d->cmd, 1, &ca, 1, &cr);
    }
}

// Clears a view, or parts of it. If it is bound, the clear becomes a part of the pass that the next draws use.
static void ClearTarget(EpiVkDevice* d, EpiVkView* v, const EpiVkClear& c, const D3D10_DDI_RECT* rects, UINT numRects)
{
    if (!HasImage(v) || d->deviceLost || ImageView(d, v) == VK_NULL_HANDLE) return;
    ++d->cntClears;
    UINT width = EpiVkMipDim(v->res->width, v->baseMip), height = EpiVkMipDim(v->res->height, v->baseMip);
    if (v->isNv12Uv) { width = EpiVkNv12UvDim(width); height = EpiVkNv12UvDim(height); }
    UINT slot = 0;
    while (slot < d->rtvCount && d->rtv[slot] != v) ++slot;
    const bool bound = slot < d->rtvCount || d->dsv == v;
    const EpiVkTargets targets = BoundTargets(d);
    const EpiVkPassSize s = PassSize(targets);
    if (bound && s.width == width && s.height == height && s.layers == v->layerCount) {
        if (d->inRendering && d->passMsrtssSamples != 0) EndRendering(d);
        if (!d->inRendering) {
            const EpiVkClear* atStart = numRects ? nullptr : &c;
            ReserveQuerySlots(d);
            if (!EnsureTargets(d, targets, atStart)) return;
            if (TargetsNeedBarrier(d, targets)) Barrier(d);
            if (!StartPass(d, targets, atStart, {}) || atStart) return;
        }
        ClearRects(d, c, slot < d->rtvCount ? slot : 0u, rects, numRects);
        return;
    }

    const EpiVkTargets one = v->kind == EpiVkViewKind::Dsv ? EpiVkTargets{ nullptr, 0, v } : EpiVkTargets{ &v, 1, nullptr };
    EndRendering(d);
    ReserveQuerySlots(d);
    if (!EnsureTargets(d, one, numRects ? nullptr : &c)) return;
    if (TargetsNeedBarrier(d, one)) Barrier(d);
    if (!StartPass(d, one, numRects ? nullptr : &c, {})) return;
    if (numRects) ClearRects(d, c, 0, rects, numRects);
    EndRendering(d);
}

static void APIENTRY VkClearRtv(D3D10DDI_HDEVICE hDev, D3D10DDI_HRENDERTARGETVIEW hRtv, FLOAT color[4])
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = static_cast<EpiVkView*>(hRtv.pDrvPrivate);
    if (!v || PredicateSkips(d)) return;
    EpiVkClear c = { v, VK_IMAGE_ASPECT_COLOR_BIT, {} };
    c.value.color = EpiVkClearColor(v->fmtInfo, color);
    ClearTarget(d, v, c, nullptr, 0);
}

static void APIENTRY VkClearDsv(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILVIEW hDsv, UINT flags, FLOAT depth, UINT8 stencil)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = static_cast<EpiVkView*>(hDsv.pDrvPrivate);
    if (!v || PredicateSkips(d)) return;
    EpiVkClear c = { v, 0, {} };
    if (flags & D3D10_DDI_CLEAR_DEPTH) c.aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (flags & D3D10_DDI_CLEAR_STENCIL) c.aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    c.aspects &= v->fmtInfo.aspect;
    const float clampedDepth = (depth == depth) ? std::min(1.0f, std::max(0.0f, depth)) : 0.0f;
    c.value.depthStencil = { clampedDepth, stencil };
    if (c.aspects) ClearTarget(d, v, c, nullptr, 0);
}

// Fills the part of a buffer that a view (and optional 1D rects) covers with one texel.
static void ClearBufferView(EpiVkDevice* d, EpiVkView* v, const uint8_t* texel, UINT texelBytes,
                            const D3D10_DDI_RECT* rects = nullptr, UINT numRects = 0)
{
    const EpiVkByteRange r = ViewRange(v);
    EpiVkResBody& b = v->res->b;
    const uint64_t totalElems = r.bytes / texelBytes;
    if (totalElems == 0) return;

    struct Span { uint64_t byteOff, byteLen; };
    std::vector<Span> spans;
    uint64_t maxSpanBytes = 0;
    if (numRects == 0 || !rects) {
        const uint64_t bytes = totalElems * texelBytes;
        spans.push_back({ 0, bytes });
        maxSpanBytes = bytes;
    } else {
        for (UINT i = 0; i < numRects; ++i) {
            if (rects[i].top > 0 || rects[i].bottom < 1) continue;
            const int64_t l = std::max<int64_t>(0, rects[i].left);
            const int64_t rr = std::min<int64_t>((int64_t)totalElems, rects[i].right);
            if (rr <= l) continue;
            const uint64_t byteOff = (uint64_t)l * texelBytes;
            const uint64_t byteLen = (uint64_t)(rr - l) * texelBytes;
            spans.push_back({ byteOff, byteLen });
            maxSpanBytes = std::max(maxSpanBytes, byteLen);
        }
        if (spans.empty()) return;
    }

    // A chunk with many texels, whose size is a multiple of all texel sizes
    const uint64_t chunk = std::min<uint64_t>(maxSpanBytes, 48u * 1024u);
    uint64_t off = 0;
    uint8_t* p = RingAlloc(d, chunk, 64u, &off);
    if (!p) return;
    for (uint64_t i = 0; i < chunk; ++i) p[i] = texel[i % texelBytes];
    if (!BeginTransfer(d, &b.use, nullptr)) return;
    Touch(d, b, true);
    ++d->cntClears;
    std::vector<VkBufferCopy> c;
    for (const Span& sp : spans) {
        for (uint64_t at = 0; at < sp.byteLen; at += chunk) {
            c.push_back({ off, b.store.offset + r.offset + sp.byteOff + at, std::min(chunk, sp.byteLen - at) });
        }
    }
    d->vk.CmdCopyBuffer(d->cmd, d->ring.buf, b.store.buf, (uint32_t)c.size(), c.data());
}

// Images are cleared through a render target view of the same texels.
static void ClearImageView(EpiVkDevice* d, const EpiVkView* v, const VkClearColorValue& value, const D3D10_DDI_RECT* rects, UINT numRects)
{
    EpiVkView target;
    target.kind = EpiVkViewKind::Rtv;
    target.res = v->res;
    target.format = v->format;
    target.fmtInfo = v->fmtInfo;
    target.dim = v->dim;
    target.baseMip = v->baseMip;
    target.baseLayer = v->baseLayer;
    target.layerCount = v->layerCount;
    target.isNv12Uv = v->isNv12Uv;
    EpiVkClear c = { &target, VK_IMAGE_ASPECT_COLOR_BIT, {} };
    c.value.color = value;
    ClearTarget(d, &target, c, rects, numRects);
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, target.imgView);
}

static void APIENTRY VkClearUavUint(D3D10DDI_HDEVICE hDev, D3D11DDI_HUNORDEREDACCESSVIEW hUav, const UINT value[4])
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = static_cast<EpiVkView*>(hUav.pDrvPrivate);
    if (!v || !v->res || d->deviceLost || PredicateSkips(d)) return;
    if (!v->res->isBuffer) {
        ClearImageView(d, v, EpiVkClearUintColor(v->fmtInfo.vkFmt, value), nullptr, 0);
        return;
    }
    uint8_t texel[16] = {};
    UINT bytes = 4;
    if (v->raw || v->structured) memcpy(texel, value, 4);
    else bytes = EpiVkTexelFromUint(v->fmtInfo.vkFmt, value, texel);
    if (bytes) ClearBufferView(d, v, texel, bytes);
}

static void ClearUavFloat(EpiVkDevice* d, EpiVkView* v, const FLOAT value[4], const D3D10_DDI_RECT* rects, UINT numRects)
{
    if (!v->res->isBuffer) {
        ClearImageView(d, v, EpiVkClearColor(v->fmtInfo, value), rects, numRects);
        return;
    }
    uint8_t texel[16] = {};
    const UINT bytes = EpiVkTexelFromFloat(v->fmtInfo.vkFmt, value, texel);
    if (bytes) ClearBufferView(d, v, texel, bytes, rects, numRects);
}

static void APIENTRY VkClearUavFloat(D3D10DDI_HDEVICE hDev, D3D11DDI_HUNORDEREDACCESSVIEW hUav, const FLOAT value[4])
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = static_cast<EpiVkView*>(hUav.pDrvPrivate);
    if (!v || !v->res || d->deviceLost || PredicateSkips(d)) return;
    ClearUavFloat(d, v, value, nullptr, 0);
}

static void APIENTRY VkClearView(D3D10DDI_HDEVICE hDev, D3D11DDI_HANDLETYPE viewType, VOID* hView,
                                 const FLOAT color[4], const D3D10_DDI_RECT* pRects, UINT numRects)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = static_cast<EpiVkView*>(hView);
    if (!v || !v->res || d->deviceLost || PredicateSkips(d)) return;
    if (!pRects) numRects = 0;
    if (viewType == D3D10DDI_HT_RENDERTARGETVIEW) {
        EpiVkClear c = { v, VK_IMAGE_ASPECT_COLOR_BIT, {} };
        c.value.color = EpiVkClearColor(v->fmtInfo, color);
        ClearTarget(d, v, c, pRects, numRects);
    } else if (viewType == D3D10DDI_HT_DEPTHSTENCILVIEW) {
        const VkImageAspectFlags aspect = v->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
        if (aspect) {
            const float depth = (color[0] == color[0]) ? std::min(1.0f, std::max(0.0f, color[0])) : 0.0f;
            EpiVkClear c = { v, aspect, {} };
            c.value.depthStencil = { depth, 0 };
            ClearTarget(d, v, c, pRects, numRects);
        }
    } else if (viewType == D3D11DDI_HT_UNORDEREDACCESSVIEW) {
        ClearUavFloat(d, v, color, pRects, numRects);
    }
}
