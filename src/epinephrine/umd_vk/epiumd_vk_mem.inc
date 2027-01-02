// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - memory, images, and the copies between them and KMD surfaces.
// Part of epiumd_vk_dev.cpp.

static const uint64_t EPI_VK_SLOT_RING_SIZE = 16ULL << 20;
static const uint64_t EPI_VK_PROBE_RING_SIZE = 4096ULL;
static const uint64_t EPI_VK_STRIP_BYTES = 4ULL << 20;    // texture uploads go through the ring in pieces of this size
static const uint32_t EPI_VK_COUNTERS = 4096u;
static const uint32_t EPI_VK_COUNTER_STRIDE = 16u;
static const uint64_t EPI_VK_COPY_WAIT_US = 4000u;        // how long to wait for another process that writes a surface
static const uint32_t EPI_VK_MAX_STALE = 8u;              // refreshes of a surface that may be skipped in a row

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

// ---- Host-visible buffers ----

static bool CreateSlab(EpiVkDevice* d, EpiVkSlab* s, uint64_t bytes, uint32_t slices, bool forceDedicated = false)
{
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (d->hasXfb) {
        bci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    }
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    EpiVkSlab n;
    VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &n.buf);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetBufferMemoryRequirements(d->dev, n.buf, &mr);
        const uint32_t memType = FindMemType(d->memProps, mr.memoryTypeBits,
                                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        // FindMemType can return a fallback. CPU accesses have no flush/invalidate path.
        const auto required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if ((d->memProps.memoryTypes[memType].propertyFlags & required) == required)
            n.alloc = AllocSubAlloc(d, mr, memType, EpiVkMemClass::LinearBuffer, /*hostMap=*/true, forceDedicated);
        if (!n.alloc.Valid() || !n.alloc.map) vr = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (vr == VK_SUCCESS) {
        vr = d->vk.BindBufferMemory(d->dev, n.buf, reinterpret_cast<VkDeviceMemory>(n.alloc.memHandle), n.alloc.offset);
    }
    if (vr != VK_SUCCESS || !n.alloc.map) {
        EpiVkLog("no memory for a buffer of %llu bytes: %d", (unsigned long long)bytes, (int)vr);
        if (n.buf) d->vk.DestroyBuffer(d->dev, n.buf, nullptr);
        if (n.alloc.Valid()) FreeSubAlloc(d, n.alloc);
        return false;
    }
    n.map = n.alloc.map;
    n.slices = slices;
    *s = n;
    return true;
}

static void DiscardSlab(EpiVkDevice* d, EpiVkSlab& s, uint64_t bytes)
{
    Discard(d, VK_OBJECT_TYPE_BUFFER, s.buf);
    DiscardSubAlloc(d, s.alloc, bytes);
    s = EpiVkSlab();
}

static void StoreSelect(EpiVkStore& st, uint32_t index)
{
    EpiVkSelectSlice(st.s, index);
    for (const EpiVkSlab& s : st.slabs) {
        if (index < s.slices) {
            st.buf = s.buf;
            st.offset = index * st.sliceBytes;
            st.map = s.map + st.offset;
            return;
        }
        index -= s.slices;
    }
}

static void StoreMarkUse(EpiVkStore& st, uint64_t serial)
{
    st.s.lastUse = serial;
    if (st.s.cur < st.sliceUse.size()) st.sliceUse[st.s.cur] = serial;
}

static uint64_t StoreCurUse(const EpiVkStore& st)
{
    return st.s.cur < st.sliceUse.size() ? st.sliceUse[st.s.cur] : st.s.lastUse;
}

static bool StoreInit(EpiVkDevice* d, EpiVkStore& st, uint64_t bytes, uint32_t align, uint32_t slices)
{
    const uint64_t sliceBytes = EpiVkAlignUp(std::max<uint64_t>(bytes, 1u), align);
    EpiVkSlab s;
    if (!CreateSlab(d, &s, sliceBytes * slices, slices)) return false;
    st = EpiVkStore();
    st.bytes = bytes;
    st.sliceBytes = sliceBytes;
    st.slabs.push_back(s);
    st.sliceUse.assign(slices, 0);
    st.s.count = slices;
    StoreSelect(st, 0);
    return true;
}

static void StoreDiscard(EpiVkDevice* d, EpiVkStore& st)
{
    for (EpiVkSlab& s : st.slabs) DiscardSlab(d, s, s.slices * st.sliceBytes);
    st = EpiVkStore();
}

// Makes the current slice one that the CPU may overwrite. The previous contents are lost.
static bool StoreRename(EpiVkDevice* d, EpiVkStore& st)
{
    uint32_t next = EpiVkFindFreeSlice(st.sliceUse.data(), (uint32_t)st.sliceUse.size(), st.s.cur, d->completed);
    if (next == EPI_VK_NO_SLICE) {
        ReapCompletedSlots(d);
        if (d->deviceLost) return false;
        next = EpiVkFindFreeSlice(st.sliceUse.data(), (uint32_t)st.sliceUse.size(), st.s.cur, d->completed);
    }
    if (next == EPI_VK_NO_SLICE) {
        const uint32_t add = EpiVkSliceGrowth(st.s.count, st.sliceBytes);
        EpiVkSlab s;
        if (add && CreateSlab(d, &s, st.sliceBytes * add, add)) {
            st.slabs.push_back(s);
            st.sliceUse.insert(st.sliceUse.end(), add, 0);
            next = EpiVkAddSlices(st.s, add);
        } else {
            const uint64_t oldest = EpiVkOldestBusySlice(st.sliceUse.data(), (uint32_t)st.sliceUse.size(), d->completed);
            EnsureSerialDone(d, oldest ? oldest : d->serial, "rename");
            if (d->deviceLost) return false;
            next = EpiVkFindFreeSlice(st.sliceUse.data(), (uint32_t)st.sliceUse.size(), st.s.cur, d->completed);
            if (next == EPI_VK_NO_SLICE) return false;
        }
    }
    StoreSelect(st, next);
    return true;
}

// Transfer area of a texture or for a present, `bytes` large, free for the CPU.
static bool StoreReserve(EpiVkDevice* d, EpiVkStore& st, uint64_t bytes, uint32_t align)
{
    if (!st.slabs.empty() && st.bytes >= bytes) return StoreRename(d, st);
    StoreDiscard(d, st);
    return StoreInit(d, st, bytes, align, 1);
}

// Memory for data that the next commands read. Returns nullptr only when the device is lost. It may submit, so nothing
// of a draw may be recorded yet when this is called.
static uint8_t* RingAlloc(EpiVkDevice* d, uint64_t bytes, uint64_t align, uint64_t* offset)
{
    EpiVkFrameSlot& s = d->slots[d->curSlot];
    if (d->deviceLost || bytes == 0 || bytes > s.ringSize) return nullptr;
    if (s.inFlight && !WaitSlot(d, d->curSlot, "ring slot")) return nullptr;
    uint64_t off = EpiVkAlignUp(s.ringPos, align);
    if (off + bytes > s.ringSize) {
        if (!SubmitAsync(d, "ring")) return nullptr;
        EpiVkFrameSlot& ns = d->slots[d->curSlot];
        if (ns.inFlight && !WaitSlot(d, d->curSlot, "ring slot")) return nullptr;
        off = 0;
        ns.ringPos = bytes;
        *offset = ns.ringBase;
        return d->ring.map + ns.ringBase;
    }
    s.ringPos = off + bytes;
    *offset = s.ringBase + off;
    return d->ring.map + s.ringBase + off;
}

// ---- Counters ----

static uint32_t AllocCounter(EpiVkDevice* d)
{
    if (!d->freeCounters.empty()) {
        const uint32_t c = d->freeCounters.back();
        d->freeCounters.pop_back();
        return c;
    }
    if (d->countersUsed < EPI_VK_COUNTERS) return d->countersUsed++;
    EpiVkLog("out of UAV counters");
    return 0;
}

static void TouchCounters(EpiVkDevice* d, bool write)
{
    EpiVkMarkUse(d->counterUse, d->epoch, write);
    d->counterLastUse = d->serial;
}

static void SetCounter(EpiVkDevice* d, uint32_t counter, uint32_t value)
{
    const uint64_t off = (uint64_t)counter * EPI_VK_COUNTER_STRIDE;
    if (d->counterLastUse <= d->completed) {
        *reinterpret_cast<volatile uint32_t*>(d->counters.map + off) = value;
        return;
    }
    if (!BeginTransfer(d, &d->counterUse, nullptr)) return;
    d->vk.CmdFillBuffer(d->cmd, d->counters.buf, off, 4, value);
    TouchCounters(d, true);
}

// ---- Images ----

static UINT RowBytes(const EpiVkResource* r, UINT mip)
{
    return (EpiVkMipDim(r->width, mip) + r->fmtInfo.blockW - 1u) / r->fmtInfo.blockW * r->fmtInfo.blockBytes;
}

static UINT Rows(const EpiVkResource* r, UINT mip)
{
    return (EpiVkMipDim(r->height, mip) + r->fmtInfo.blockH - 1u) / r->fmtInfo.blockH;
}

static UINT PitchToTexels(const EpiVkFormatInfo& f, UINT pitch) { return pitch / f.blockBytes * f.blockW; }

static UINT MipDepth(const EpiVkResource* r, UINT mip)
{
    return r->dim == D3D10DDIRESOURCE_TEXTURE3D ? EpiVkMipDim(r->depth, mip) : 1u;
}

static EpiVkLinearDesc LinearDesc(const EpiVkResource* r)
{
    EpiVkLinearDesc l = {};
    l.width = r->width;
    l.height = r->height;
    l.depth = r->dim == D3D10DDIRESOURCE_TEXTURE3D ? r->depth : 1u;
    l.mips = r->mipLevels;
    l.layers = r->arraySize;
    l.blockW = r->fmtInfo.blockW;
    l.blockH = r->fmtInfo.blockH;
    l.blockBytes = r->fmtInfo.blockBytes;
    return l;
}

// The aspect that copies between buffers and the image use. Stencil is not transferred.
static VkImageAspectFlags BufferAspect(const EpiVkFormatInfo& f)
{
    return (f.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

static const VkFormatProperties& FormatProps(EpiVkDevice* d, VkFormat f)
{
    auto it = d->formatProps.find((uint32_t)f);
    if (it != d->formatProps.end()) return it->second;
    VkFormatProperties p = {};
    if (f != VK_FORMAT_UNDEFINED) d->vk.GetPhysicalDeviceFormatProperties(d->physDev, f, &p);
    return d->formatProps.emplace((uint32_t)f, p).first->second;
}

static bool CreateImage(EpiVkDevice* d, EpiVkResource* r)
{
    if (r->fmtInfo.vkFmt == VK_FORMAT_UNDEFINED) {
        EpiVkLog("Unsupported DXGI_FORMAT %u for %ux%u", (UINT)r->format, r->width, r->height);
        return false;
    }
    if (r->isNv12) {
        if (r->isTiled || r->samples > 1u || r->dim == D3D10DDIRESOURCE_TEXTURE1D || r->dim == D3D10DDIRESOURCE_TEXTURE3D) {
            EpiVkLog("CreateImage(NV12) refused: tiled=%d samples=%u dim=%u", (int)r->isTiled, r->samples, (UINT)r->dim);
            return false;
        }
        const VkFormat yFmts[2] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UINT };
        const VkFormat uvFmts[2] = { VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UINT };
        const VkFormatFeatureFlags yFf = FormatProps(d, VK_FORMAT_R8_UNORM).optimalTilingFeatures;
        const VkFormatFeatureFlags uvFf = FormatProps(d, VK_FORMAT_R8G8_UNORM).optimalTilingFeatures;
        const bool needRt = (r->bindFlags & D3D10_DDI_BIND_RENDER_TARGET) != 0u;

        auto makePlane = [&](VkFormat fmt, const VkFormat fmtList[2], VkFormatFeatureFlags ff,
                             UINT w, UINT h, VkImage* outImg, EpiVkSubAlloc* outAlloc, uint64_t* outBytes) -> VkResult {
            VkImageFormatListCreateInfo fli = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            fli.viewFormatCount = 2u;
            fli.pViewFormats = fmtList;
            VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ici.pNext = &fli;
            ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = fmt;
            ici.extent = { w, h, 1u };
            ici.mipLevels = r->mipLevels;
            ici.arrayLayers = r->arraySize;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (needRt || (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkResult vr = d->vk.CreateImage(d->dev, &ici, nullptr, outImg);
            if (vr == VK_SUCCESS) {
                VkMemoryRequirements mr = {};
                d->vk.GetImageMemoryRequirements(d->dev, *outImg, &mr);
                const uint32_t memType = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                *outBytes = mr.size;
                *outAlloc = AllocSubAlloc(d, mr, memType, EpiVkMemClass::OptimalImage, /*hostMap=*/false);
                if (!outAlloc->Valid()) vr = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                else vr = d->vk.BindImageMemory(d->dev, *outImg, reinterpret_cast<VkDeviceMemory>(outAlloc->memHandle), outAlloc->offset);
            }
            if (vr != VK_SUCCESS) {
                if (*outImg) { d->vk.DestroyImage(d->dev, *outImg, nullptr); *outImg = VK_NULL_HANDLE; }
                if (outAlloc->Valid()) { FreeSubAlloc(d, *outAlloc); *outAlloc = EpiVkSubAlloc(); }
            }
            return vr;
        };

        EpiVkResBody& b = r->b;
        VkResult vr = makePlane(VK_FORMAT_R8_UNORM, yFmts, yFf, r->width, r->height, &b.img, &b.imgAlloc, &b.imgBytes);
        if (vr == VK_SUCCESS) {
            vr = makePlane(VK_FORMAT_R8G8_UNORM, uvFmts, uvFf,
                           EpiVkNv12UvDim(r->width), EpiVkNv12UvDim(r->height),
                           &b.nv12UvImg, &b.nv12UvAlloc, &b.nv12UvBytes);
        }
        if (vr != VK_SUCCESS) {
            EpiVkLog("no NV12 image %ux%u mips=%u layers=%u -> %d", r->width, r->height, r->mipLevels, r->arraySize, (int)vr);
            if (b.img) { d->vk.DestroyImage(d->dev, b.img, nullptr); b.img = VK_NULL_HANDLE; }
            if (b.imgAlloc.Valid()) { FreeSubAlloc(d, b.imgAlloc); b.imgAlloc = EpiVkSubAlloc(); }
            if (b.nv12UvImg) { d->vk.DestroyImage(d->dev, b.nv12UvImg, nullptr); b.nv12UvImg = VK_NULL_HANDLE; }
            if (b.nv12UvAlloc.Valid()) { FreeSubAlloc(d, b.nv12UvAlloc); b.nv12UvAlloc = EpiVkSubAlloc(); }
            return false;
        }
        return true;
    }
    const VkFormatFeatureFlags ff = FormatProps(d, r->fmtInfo.vkFmt).optimalTilingFeatures;
    const bool depth = (r->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkFormat sparseFmtListArr[6] = {};
    VkImageFormatListCreateInfo sparseFmtListCi = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
    if (r->isTiled) {
        if (!d->hasSparseResidency) {
            EpiVkLog("CreateImage(tiled) refused: Vulkan sparse residency unavailable");
            return false;
        }
        // Tier 2 tiled textures are 2D / 2D-Array / Cube (1D forces TILE6_LINEAR on Turnip; 3D requires Tier 3).
        if (r->dim == D3D10DDIRESOURCE_TEXTURE1D || r->dim == D3D10DDIRESOURCE_TEXTURE3D) {
            EpiVkLog("CreateImage(tiled) refused: unsupported tiled dim=%u", (UINT)r->dim);
            return false;
        }
        // Turnip a6xx requires TILE6_3 for SPARSE_RESIDENCY_BIT: NEVER set bare MUTABLE_FORMAT_BIT without an
        // explicit non-swapped VkImageFormatListCreateInfo, otherwise Turnip falls back to TILE6_LINEAR.
        ici.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
        if (d->hasSparseResidencyAliased) ici.flags |= VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
        if (!depth && EpiVkIsTypelessFormat(r->format)) {
            const uint32_t cnt = EpiVkSparseMutableFormatList(r->format, sparseFmtListArr);
            if (cnt > 0u) {
                sparseFmtListCi.viewFormatCount = cnt;
                sparseFmtListCi.pViewFormats = sparseFmtListArr;
                ici.pNext = &sparseFmtListCi;
                ici.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
                if (r->fmtInfo.blockW == 1u) ici.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
            }
        }
    } else {
        // Non-tiled path stays unchanged: a typed swapchain can still get an sRGB view.
        ici.flags = EpiVkImageBaseFlags(depth, r->fmtInfo.blockW);
    }
    ici.imageType = (r->dim == D3D10DDIRESOURCE_TEXTURE1D) ? VK_IMAGE_TYPE_1D
                  : (r->dim == D3D10DDIRESOURCE_TEXTURE3D) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    if (r->dim == D3D10DDIRESOURCE_TEXTURECUBE) ici.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.format = r->fmtInfo.vkFmt;
    ici.extent = { r->width, r->height, r->depth };
    ici.mipLevels = r->mipLevels;
    ici.arrayLayers = r->arraySize;
    ici.samples = (VkSampleCountFlagBits)r->samples;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (depth) {
        ici.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else if (r->fmtInfo.blockW == 1u) {
        // Typeless textures may get views in a format that supports more than this one. UAVs are cleared as render targets.
        const bool needRt = (r->bindFlags & (D3D10_DDI_BIND_RENDER_TARGET | D3D11_DDI_BIND_UNORDERED_ACCESS)) != 0u;
        if (needRt || (!r->isTiled && (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)))
            ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (r->bindFlags & D3D11_DDI_BIND_UNORDERED_ACCESS) ici.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (ici.imageType == VK_IMAGE_TYPE_3D && needRt)
            ici.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        if (!r->isTiled && d->hasMsrtss && ici.imageType == VK_IMAGE_TYPE_2D && r->samples == 1u && (r->bindFlags & D3D10_DDI_BIND_RENDER_TARGET)) {
            ici.flags |= VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
            r->msrtssCapable = true;
        }
    }
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    EpiVkResBody& b = r->b;
    VkResult vr = d->vk.CreateImage(d->dev, &ici, nullptr, &b.img);
    if (vr == VK_SUCCESS) {
        if (r->isTiled) {
            VkMemoryRequirements mr = {};
            d->vk.GetImageMemoryRequirements(d->dev, b.img, &mr);
            b.imgBytes = mr.size;
            if (!InitTiledImageLayout(d, r)) vr = VK_ERROR_OUT_OF_HOST_MEMORY;
        } else {
            VkMemoryRequirements mr = {};
            d->vk.GetImageMemoryRequirements(d->dev, b.img, &mr);
            const uint32_t memType = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            b.imgBytes = mr.size;
            b.imgAlloc = AllocSubAlloc(d, mr, memType, EpiVkMemClass::OptimalImage, /*hostMap=*/false);
            if (!b.imgAlloc.Valid()) {
                vr = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            } else {
                vr = d->vk.BindImageMemory(d->dev, b.img, reinterpret_cast<VkDeviceMemory>(b.imgAlloc.memHandle), b.imgAlloc.offset);
            }
        }
    }
    if (vr != VK_SUCCESS) {
        EpiVkLog("no image %ux%ux%u mips=%u layers=%u samples=%u fmt=%u(vk=%u) bytes=%llu -> %d", r->width, r->height, r->depth,
                 r->mipLevels, r->arraySize, r->samples, (UINT)r->format, (UINT)r->fmtInfo.vkFmt, (unsigned long long)b.imgBytes, (int)vr);
        if (b.img) d->vk.DestroyImage(d->dev, b.img, nullptr);
        if (b.imgAlloc.Valid()) FreeSubAlloc(d, b.imgAlloc);
        b.img = VK_NULL_HANDLE;
        b.imgAlloc = EpiVkSubAlloc();
        return false;
    }
    return true;
}

// Gives a new image its layout and, unless the caller overwrites everything, zeros. Keep GENERAL across transfers and rendering.
static void InitImage(EpiVkDevice* d, EpiVkResource* r, bool overwrite)
{
    EpiVkResBody& b = r->b;
    EndRendering(d);
    if (!EnsureCmd(d)) return;
    VkImageMemoryBarrier ib[2] = {};
    ib[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ib[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    ib[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib[0].image = b.img;
    ib[0].subresourceRange = { r->fmtInfo.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    uint32_t barCount = 1u;
    if (b.nv12UvImg) {
        ib[1] = ib[0];
        ib[1].image = b.nv12UvImg;
        ib[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
        barCount = 2u;
    }
    d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                             0, nullptr, 0, nullptr, barCount, ib);
    b.imgReady = true;
    if (overwrite || r->isTiled || r->fmtInfo.blockW != 1u) return;
    if (r->fmtInfo.aspect & VK_IMAGE_ASPECT_COLOR_BIT) {
        const VkClearColorValue zero = {};
        d->vk.CmdClearColorImage(d->cmd, b.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &ib[0].subresourceRange);
        if (b.nv12UvImg) {
            d->vk.CmdClearColorImage(d->cmd, b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &ib[1].subresourceRange);
        }
    } else {
        const VkClearDepthStencilValue zero = {};
        d->vk.CmdClearDepthStencilImage(d->cmd, b.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &ib[0].subresourceRange);
    }
    Touch(d, b, true);
}

// ---- KMD surfaces ----

static void CopyRows(uint8_t* dst, uint64_t dstPitch, const uint8_t* src, uint64_t srcPitch, UINT rowBytes, UINT rows)
{
    for (UINT y = 0; y < rows; ++y) memcpy(dst + y * dstPitch, src + y * srcPitch, rowBytes);
}

static HRESULT WaitPagingFence(EpiVkDevice* d, HRESULT hr, UINT64 value)
{
    const bool isPending = (hr == E_PENDING || hr == (HRESULT)0x00000103L);
    if (!isPending && FAILED(hr)) return hr;
    if (value == 0) return isPending ? S_OK : hr;
    if (d->pagingFenceCpu && *d->pagingFenceCpu >= value) {
        MemoryBarrier();
        return S_OK;
    }
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
    w.ObjectCount = 1;
    w.ObjectHandleArray = &d->hPagingFence;
    w.FenceValueArray = &value;
    const HRESULT waitHr = d->kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
    MemoryBarrier();
    return SUCCEEDED(waitHr) ? S_OK : waitHr;
}

static HRESULT MakeResident(EpiVkDevice* d, D3DKMT_HANDLE hAlloc)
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

static HRESULT MapGpuVa(EpiVkDevice* d, D3DKMT_HANDLE hAlloc, uint64_t bytes, D3DGPU_VIRTUAL_ADDRESS* va)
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

static uint8_t* LockSurface(EpiVkDevice* d, D3DKMT_HANDLE hAlloc)
{
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = hAlloc;
    const HRESULT hr = d->kt->pfnLock2Cb(d->hRtDevice.handle, &lk);
    if (SUCCEEDED(hr) && lk.pData) return static_cast<uint8_t*>(lk.pData);
    EpiVkLog("Lock2 hAlloc=0x%X -> 0x%08X", hAlloc, (UINT)hr);
    return nullptr;
}

// Creates a VkBuffer that covers the allocation, with its trailer.
static bool ImportSurface(EpiVkDevice* d, EpiVkResBody& b, uint64_t bytes)
{
    if (!b.kmdGpuVa || b.kmdCached) return false;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &b.kmdBuf);
    if (vr == VK_SUCCESS) {
        VkMemoryRequirements mr = {};
        d->vk.GetBufferMemoryRequirements(d->dev, b.kmdBuf, &mr);
        VkImportEpinephrineGpuVaInfoEPI imp = {};
        imp.sType = VK_STRUCTURE_TYPE_IMPORT_EPINEPHRINE_GPUVA_INFO_EPI;
        imp.gpu_va = b.kmdGpuVa;
        imp.size_bytes = bytes;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.pNext = &imp;
        mai.allocationSize = std::max<uint64_t>(mr.size, bytes);
        mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &b.kmdMem);
        if (vr == VK_SUCCESS) vr = d->vk.BindBufferMemory(d->dev, b.kmdBuf, b.kmdMem, 0);
    }
    if (vr == VK_SUCCESS) return true;
    EpiVkLog("ImportGpuVa va=0x%llX bytes=0x%llX -> %d", (unsigned long long)b.kmdGpuVa, (unsigned long long)bytes, (int)vr);
    if (b.kmdBuf) { d->vk.DestroyBuffer(d->dev, b.kmdBuf, nullptr); b.kmdBuf = VK_NULL_HANDLE; }
    if (b.kmdMem) { d->vk.FreeMemory(d->dev, b.kmdMem, nullptr); b.kmdMem = VK_NULL_HANDLE; }
    return false;
}

// Makes the KMD allocation of a resource usable: resident, mapped for the GPU or, if that may not touch it, for the CPU.
static bool AttachSurface(EpiVkDevice* d, EpiVkResBody& b, uint64_t allocBytes, bool hasTrailer, bool cpuVisible)
{
    const HRESULT hrRes = MakeResident(d, b.hAlloc);
    bool imported = false;
    if (SUCCEEDED(hrRes) && !b.kmdCached) {
        const HRESULT hrVa = MapGpuVa(d, b.hAlloc, allocBytes, &b.kmdGpuVa);
        if (SUCCEEDED(hrVa) && b.kmdGpuVa) imported = ImportSurface(d, b, allocBytes);
        else EpiVkLog("MapGpuVa hAlloc=0x%X -> 0x%08X", b.hAlloc, (UINT)hrVa);
    }
    if (cpuVisible && (hasTrailer || !imported)) b.kmdMap = LockSurface(d, b.hAlloc);
    if (hasTrailer && b.kmdMap) b.trailer = reinterpret_cast<EPI_SURFACE_TRAILER*>(b.kmdMap + allocBytes - EPI_SURFACE_TRAILER_BYTES);
    return imported || b.kmdMap != nullptr;
}

// The stamp tells when somebody else has written the surface. Without one it can change unnoticed.
static bool HasStamp(const EpiVkResBody& b)
{
    return b.trailer != nullptr && b.kmdBuf != VK_NULL_HANDLE && b.trailer->Unstamped == 0;
}

static uint64_t NewStamp()
{
    static volatile LONG s_Count;
    return ((uint64_t)GetCurrentProcessId() << 32) | (uint32_t)InterlockedIncrement(&s_Count);
}

// Records a new stamp behind a GPU write to the surface.
static void StampSurface(EpiVkDevice* d, EpiVkResBody& b)
{
    if (!b.trailer) return;
    b.stampSeen = NewStamp();
    b.stampSerial = d->serial;
    const uint64_t at = (uint64_t)(reinterpret_cast<uint8_t*>(b.trailer) - b.kmdMap) + offsetof(EPI_SURFACE_TRAILER, Stamp);
    // The pixel copy and trailer update write disjoint ranges. Order the writes
    // explicitly so a later stamp cannot execute ahead of the pixel transfer.
    EmitBarrier(d, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    d->vk.CmdUpdateBuffer(d->cmd, b.kmdBuf, at, sizeof(b.stampSeen), &b.stampSeen);
}

static VkBufferImageCopy SurfaceRegion(const EpiVkResource* r, uint64_t offset, UINT pitch)
{
    VkBufferImageCopy reg = {};
    reg.bufferOffset = offset;
    reg.bufferRowLength = PitchToTexels(r->fmtInfo, pitch);
    reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    reg.imageExtent = { r->width, r->height, 1 };
    return reg;
}

// Copies the pixels of a surface that only the CPU can access. False when another process was writing all the time;
// `dst` then holds a mixture of two frames.
static bool ReadSurface(EpiVkResBody& b, uint8_t* dst, UINT dstPitch, UINT rowBytes, UINT rows)
{
    const uint64_t t0 = NowUs();
    for (;;) {
        const bool late = NowUs() - t0 >= EPI_VK_COPY_WAIT_US;
        LONG token = 0;
        const bool quiet = !b.trailer || EpiVkReadBegin(&b.trailer->Writer, &token);
        if (quiet || late) {
            CopyRows(dst, dstPitch, b.kmdMap, b.kmdPitch, rowBytes, rows);
            if (quiet && (!b.trailer || EpiVkReadEnd(&b.trailer->Writer, token))) return true;
            if (late) return false;
        } else {
            SwitchToThread();
        }
    }
}

static uint64_t Nv12SurfaceSliceBytes(const EpiVkResource* r, UINT pitch)
{
    return EpiVkAlignUp((uint64_t)pitch * (r->height + EpiVkNv12UvDim(r->height)), 256u);
}

static void RecordNv12BufferCopy(EpiVkDevice* d, const EpiVkResource* r, VkBuffer buf, uint64_t baseOffset, UINT pitch, bool toImage)
{
    const uint64_t sliceBytes = Nv12SurfaceSliceBytes(r, pitch);
    const UINT uvW = EpiVkNv12UvDim(r->width), uvH = EpiVkNv12UvDim(r->height);
    const uint64_t uvOff = EpiVkNv12UvOffset(pitch, r->height);
    for (UINT layer = 0; layer < r->arraySize; ++layer) {
        const uint64_t off = baseOffset + (uint64_t)layer * sliceBytes;
        VkBufferImageCopy yReg = {};
        yReg.bufferOffset = off;
        yReg.bufferRowLength = pitch;
        yReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1 };
        yReg.imageExtent = { r->width, r->height, 1 };
        VkBufferImageCopy uvReg = {};
        uvReg.bufferOffset = off + uvOff;
        uvReg.bufferRowLength = pitch / 2u;
        uvReg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1 };
        uvReg.imageExtent = { uvW, uvH, 1 };
        if (toImage) {
            d->vk.CmdCopyBufferToImage(d->cmd, buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &yReg);
            d->vk.CmdCopyBufferToImage(d->cmd, buf, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &uvReg);
        } else {
            d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &yReg);
            d->vk.CmdCopyImageToBuffer(d->cmd, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &uvReg);
        }
    }
}

// Ensures the D3D11 WDDM device (d->hRtDevice) and its GPU-imported KMD surfaces are resumed and mapped in the
// process GpuMmu page tables before Turnip's separate WDDM device submits commands touching b.kmdBuf.
// Zero-syscall fast path during active rendering; triggers only after Offer/Reclaim/Trim or >= 500 ms idle/PLM gap.
static void EnsureKmdSurfacesResident(EpiVkDevice* d)
{
    if (!d || d->deviceLost || d->kmdResources.empty() || !d->hPagingQueue || !d->kt || !d->kt->pfnMakeResidentCb) return;
    const ULONGLONG now = GetTickCount64();
    if (!EpiVkShouldResumeKmdResidency(d->kmdResidencyDirty, d->kmdLastResumeTick, now)) return;

    D3DKMT_HANDLE stackAllocs[64];
    std::vector<D3DKMT_HANDLE> heapAllocs;
    UINT count = 0;
    for (const EpiVkResource* r : d->kmdResources) {
        if (!r || !r->b.hAlloc || !r->b.kmdBuf) continue;
        if (count < 64u) {
            stackAllocs[count++] = r->b.hAlloc;
        } else {
            if (heapAllocs.empty()) heapAllocs.assign(stackAllocs, stackAllocs + count);
            heapAllocs.push_back(r->b.hAlloc);
            ++count;
        }
    }
    if (count == 0u) {
        d->kmdLastResumeTick = now;
        d->kmdResidencyDirty = false;
        return;
    }

    if (d->hContext && d->kt->pfnSubmitCommandCb) {
        D3DDDICB_SUBMITCOMMAND sc = {};
        sc.Flags.NullRendering = 1;
        sc.BroadcastContextCount = 1;
        sc.BroadcastContext[0] = d->hContext;
        (void)d->kt->pfnSubmitCommandCb(d->hRtDevice.handle, &sc);
    }

    D3DKMT_HANDLE* const list = heapAllocs.empty() ? stackAllocs : heapAllocs.data();
    D3DDDI_MAKERESIDENT mr = {};
    mr.hPagingQueue = d->hPagingQueue;
    mr.NumAllocations = count;
    mr.AllocationList = list;
    mr.Flags.MustSucceed = 1;
    const HRESULT rawHr = d->kt->pfnMakeResidentCb(d->hRtDevice.handle, &mr);
    const HRESULT hr = WaitPagingFence(d, rawHr, mr.PagingFenceValue);
    if (SUCCEEDED(hr) && d->kt->pfnEvictCb) {
        D3DDDICB_EVICT ev = {};
        ev.NumAllocations = count;
        ev.AllocationList = list;
        (void)d->kt->pfnEvictCb(d->hRtDevice.handle, &ev);
    } else if (FAILED(hr)) {
        EpiVkLog("EnsureKmdSurfacesResident(%u) failed -> 0x%08X", count, (UINT)hr);
    }
    d->kmdLastResumeTick = now;
    d->kmdResidencyDirty = false;
}

// KMD surface -> image
static void SyncKmdToImage(EpiVkDevice* d, EpiVkResource* r)
{
    EpiVkResBody& b = r->b;
    if (b.kmdBuf) {
        EnsureKmdSurfacesResident(d);
        // Read the stamp first: a write that comes in between is then seen again the next time.
        if (b.trailer) b.stampSeen = b.trailer->Stamp;
        if (!BeginTransfer(d, &b.use, &b.kmdUse)) return;
        Touch(d, b, true);
        if (r->isNv12) {
            RecordNv12BufferCopy(d, r, b.kmdBuf, 0, b.kmdPitch, true);
        } else {
            const VkBufferImageCopy reg = SurfaceRegion(r, 0, b.kmdPitch);
            d->vk.CmdCopyBufferToImage(d->cmd, b.kmdBuf, b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        }
        b.kmdDirtyToImg = false;
        return;
    }
    if (!b.kmdMap) { b.kmdDirtyToImg = false; return; }

    if (r->isNv12) {
        const UINT pitch = EpiVkNv12RowPitch(r->width);
        const uint64_t sliceBytes = Nv12SurfaceSliceBytes(r, pitch);
        const uint64_t totalBytes = sliceBytes * r->arraySize;
        if (!StoreReserve(d, b.store, totalBytes, 256u)) return;
        const UINT uvH = EpiVkNv12UvDim(r->height);
        const UINT uvRowBytes = EpiVkNv12UvDim(r->width) * 2u;
        const uint64_t kmdSliceBytes = Nv12SurfaceSliceBytes(r, b.kmdPitch);
        for (UINT layer = 0; layer < r->arraySize; ++layer) {
            const uint8_t* srcSlice = b.kmdMap + (size_t)layer * kmdSliceBytes;
            uint8_t* dstSlice = b.store.map + (size_t)layer * sliceBytes;
            CopyRows(dstSlice, pitch, srcSlice, b.kmdPitch, r->width, r->height);
            CopyRows(dstSlice + EpiVkNv12UvOffset(pitch, r->height), pitch,
                     srcSlice + EpiVkNv12UvOffset(b.kmdPitch, r->height), b.kmdPitch, uvRowBytes, uvH);
        }
        b.staleReads = 0;
        if (!BeginTransfer(d, &b.use, nullptr)) return;
        Touch(d, b, true);
        RecordNv12BufferCopy(d, r, b.store.buf, b.store.offset, pitch, true);
        StoreMarkUse(b.store, d->serial);
        b.kmdDirtyToImg = false;
        return;
    }

    const UINT rowBytes = RowBytes(r, 0), rows = Rows(r, 0), pitch = EpiVkLinearPitch(rowBytes, r->fmtInfo.blockBytes);
    if (!StoreReserve(d, b.store, (uint64_t)pitch * rows, EpiVkLinearAlign(r->fmtInfo.blockBytes))) return;
    if (!ReadSurface(b, b.store.map, pitch, rowBytes, rows)) {
        ++d->cntStale;
        // Show the previous frame again rather than a mixture of two; the surface stays dirty.
        if (b.lastUse != 0 && ++b.staleReads <= EPI_VK_MAX_STALE) return;
    }
    b.staleReads = 0;
    if (!BeginTransfer(d, &b.use, nullptr)) return;
    Touch(d, b, true);
    const VkBufferImageCopy reg = SurfaceRegion(r, b.store.offset, pitch);
    d->vk.CmdCopyBufferToImage(d->cmd, b.store.buf, b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    StoreMarkUse(b.store, d->serial);
    b.kmdDirtyToImg = false;
}

// Image -> KMD surface. When only the CPU can write the surface, FinishPublish does that after the submit.
static void SyncImageToKmd(EpiVkDevice* d, EpiVkResource* r)
{
    EpiVkResBody& b = r->b;
    if (b.kmdBuf) {
        EnsureKmdSurfacesResident(d);
        if (!BeginTransfer(d, &b.kmdUse, &b.use)) return;
        Touch(d, b, false);
        if (r->isNv12) {
            RecordNv12BufferCopy(d, r, b.kmdBuf, 0, b.kmdPitch, false);
        } else {
            const VkBufferImageCopy reg = SurfaceRegion(r, 0, b.kmdPitch);
            d->vk.CmdCopyImageToBuffer(d->cmd, b.img, VK_IMAGE_LAYOUT_GENERAL, b.kmdBuf, 1, &reg);
        }
        StampSurface(d, b);
        b.imgDirtyToKmd = false;
        return;
    }
    if (!b.kmdMap) return;
    if (r->isNv12) {
        const UINT pitch = EpiVkNv12RowPitch(r->width);
        const uint64_t totalBytes = Nv12SurfaceSliceBytes(r, pitch) * r->arraySize;
        if (!StoreReserve(d, b.store, totalBytes, 256u)) return;
        if (!BeginTransfer(d, nullptr, &b.use)) return;
        Touch(d, b, false);
        RecordNv12BufferCopy(d, r, b.store.buf, b.store.offset, pitch, false);
        StoreMarkUse(b.store, d->serial);
        b.imgDirtyToKmd = false;
        b.cpuPublish = true;
        return;
    }
    const UINT rows = Rows(r, 0), pitch = EpiVkLinearPitch(RowBytes(r, 0), r->fmtInfo.blockBytes);
    if (!StoreReserve(d, b.store, (uint64_t)pitch * rows, EpiVkLinearAlign(r->fmtInfo.blockBytes))) return;
    if (!BeginTransfer(d, nullptr, &b.use)) return;
    Touch(d, b, false);
    const VkBufferImageCopy reg = SurfaceRegion(r, b.store.offset, pitch);
    d->vk.CmdCopyImageToBuffer(d->cmd, b.img, VK_IMAGE_LAYOUT_GENERAL, b.store.buf, 1, &reg);
    StoreMarkUse(b.store, d->serial);
    b.imgDirtyToKmd = false;
    b.cpuPublish = true;
}

// CPU write into a KMD surface at a pixel position. Updates the shared trailer stamp so GPU readers in other
// processes notice CPU-fallback writes rather than trusting a stale stamp.
static uint64_t WriteSurface(EpiVkResBody& b, UINT x, UINT y, UINT pixelBytes, const uint8_t* src, UINT srcPitch, UINT rowBytes, UINT rows)
{
    const LONG token = b.trailer ? EpiVkWriteBegin(&b.trailer->Writer) : 0;
    CopyRows(b.kmdMap + (size_t)y * b.kmdPitch + (size_t)x * pixelBytes, b.kmdPitch, src, srcPitch, rowBytes, rows);
    uint64_t stamp = 0;
    if (b.trailer) {
        stamp = NewStamp();
        MemoryBarrier();
        b.trailer->Stamp = stamp;
        EpiVkWriteEnd(&b.trailer->Writer, token);
    }
    return stamp;
}

static void FinishPublish(EpiVkResource* r)
{
    EpiVkResBody& b = r->b;
    if (!b.cpuPublish) return;
    b.cpuPublish = false;
    if (r->isNv12) {
        const UINT pitch = EpiVkNv12RowPitch(r->width);
        const UINT uvH = EpiVkNv12UvDim(r->height);
        const UINT uvRowBytes = EpiVkNv12UvDim(r->width) * 2u;
        const uint64_t srcSliceBytes = Nv12SurfaceSliceBytes(r, pitch);
        const uint64_t kmdSliceBytes = Nv12SurfaceSliceBytes(r, b.kmdPitch);
        const LONG token = b.trailer ? EpiVkWriteBegin(&b.trailer->Writer) : 0;
        for (UINT layer = 0; layer < r->arraySize; ++layer) {
            const uint8_t* srcSlice = b.store.map + (size_t)layer * srcSliceBytes;
            uint8_t* dstSlice = b.kmdMap + (size_t)layer * kmdSliceBytes;
            CopyRows(dstSlice, b.kmdPitch, srcSlice, pitch, r->width, r->height);
            CopyRows(dstSlice + EpiVkNv12UvOffset(b.kmdPitch, r->height), b.kmdPitch,
                     srcSlice + EpiVkNv12UvOffset(pitch, r->height), pitch, uvRowBytes, uvH);
        }
        if (b.trailer) {
            const uint64_t stamp = NewStamp();
            MemoryBarrier();
            b.trailer->Stamp = stamp;
            EpiVkWriteEnd(&b.trailer->Writer, token);
            b.stampSeen = stamp;
        }
        return;
    }
    const UINT rowBytes = RowBytes(r, 0);
    const uint64_t stamp = WriteSurface(b, 0, 0, r->fmtInfo.blockBytes, b.store.map, EpiVkLinearPitch(rowBytes, r->fmtInfo.blockBytes), rowBytes, Rows(r, 0));
    if (stamp) b.stampSeen = stamp;
}

// Submits. Everything rendered so far becomes visible to other processes, not only the surface that is presented:
// DirectComposition draws glyph and icon atlases and presents just one surface, so all dirty images are written back.
// Returns the number of surfaces written.
static UINT PublishAndSubmit(EpiVkDevice* d, const char* where)
{
    UINT n = 0;
    for (EpiVkResource* r : d->kmdResources) {
        if (r->b.imgDirtyToKmd) { SyncImageToKmd(d, r); ++n; }
    }
    if (d->kmdResidencyDirty) EnsureKmdSurfacesResident(d);
    SubmitAndWait(d, where);
    for (EpiVkResource* r : d->kmdResources) {
        if (!d->deviceLost) FinishPublish(r);
        // Other processes (GDI, WARP) may update shared surfaces (both opened and created) without a stamp between frames.
        const bool shared = r->b.kmdOpened || (r->miscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
        if (shared && !r->b.imgDirtyToKmd && !HasStamp(r->b)) r->b.kmdDirtyToImg = true;
    }
    return n;
}

// Makes the image usable for the next commands: it has defined contents, and the latest ones of a shared surface.
// `overwrite`: the caller is going to replace all of it.
static bool EnsureImage(EpiVkDevice* d, EpiVkResource* r, bool overwrite)
{
    EpiVkResBody& b = r->b;
    if (!b.img || d->deviceLost) return false;
    const bool shared = b.kmdOpened || (r->miscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
    if (!b.imgDirtyToKmd && b.stampSerial != d->serial && b.stampSerial <= d->completed) {
        if (HasStamp(b)) {
            if (b.trailer->Stamp != b.stampSeen) b.kmdDirtyToImg = true;
        } else if (shared && b.trailer && b.trailer->Unstamped != 0) {
            b.kmdDirtyToImg = true;
            b.stampSerial = d->serial;
        }
    }
    if (!b.imgReady) InitImage(d, r, overwrite || b.kmdDirtyToImg);
    if (b.kmdDirtyToImg) {
        if (overwrite) b.kmdDirtyToImg = false;
        else if (!b.imgDirtyToKmd) SyncKmdToImage(d, r);
    }
    return b.imgReady;
}

// The image has been written by a recorded command.
static void ImageWritten(EpiVkResource* r)
{
    if (r->b.hAlloc) { r->b.imgDirtyToKmd = true; r->b.kmdDirtyToImg = false; }
}

// ---- Uploads ----

// New memory for a buffer that the CPU is going to fill
static bool RenameBuffer(EpiVkDevice* d, EpiVkResource* r)
{
    EpiVkStore& st = r->b.store;
    const VkBuffer buf = st.buf;
    const uint64_t offset = st.offset;
    if (!StoreRename(d, st)) return false;
    if (st.buf == buf && st.offset == offset) return true;
    if (r->bindFlags & (D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_INDEX_BUFFER)) d->dirty |= EpiVkDirtyVertex;
    if (r->bindFlags & ~(UINT)(D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_INDEX_BUFFER))
        d->dirty |= EpiVkDirtyBindings | EpiVkDirtyCompute;
    return true;
}

// Data for a part of a buffer, or all of it when len == bytes
static void UpdateBuffer(EpiVkDevice* d, EpiVkResource* r, uint64_t off, uint64_t len, const void* data, UINT copyFlags)
{
    EpiVkStore& st = r->b.store;
    if (!st.buf || off >= st.bytes) return;
    len = std::min(len, st.bytes - off);
    if (len == 0) return;
    if (!r->isTiled && st.map) {
        const bool all = (off == 0 && len == st.bytes) || (copyFlags & D3D11_1DDI_COPY_DISCARD);
        if (all && !RenameBuffer(d, r)) return;
        if (StoreCurUse(st) <= d->completed || (copyFlags & D3D11_1DDI_COPY_NO_OVERWRITE)) {
            memcpy(st.map + off, data, (size_t)len);
            return;
        }
    }
    const uint8_t* src = static_cast<const uint8_t*>(data);
    while (len) {
        const uint64_t n = std::min<uint64_t>(len, EPI_VK_STRIP_BYTES);
        uint64_t roff = 0;
        uint8_t* p = RingAlloc(d, n, 64, &roff);
        if (!p) return;
        memcpy(p, src, (size_t)n);
        if (!BeginTransfer(d, &r->b.use, nullptr)) return;
        Touch(d, r->b, true);
        const VkBufferCopy bc = { roff, st.offset + off, n };
        d->vk.CmdCopyBuffer(d->cmd, d->ring.buf, st.buf, 1, &bc);
        src += n;
        off += n;
        len -= n;
    }
}

static void UploadTextureNv12Planes(EpiVkDevice* d, EpiVkResource* r, UINT layer,
                                    const uint8_t* ySrc, UINT yStride,
                                    const uint8_t* uvSrc, UINT uvStride,
                                    UINT width, UINT height)
{
    if (!d || !r || !r->isNv12 || !ySrc || !uvSrc || layer >= r->arraySize) return;
    const UINT copyW = std::min(width, r->width);
    const UINT copyH = std::min(height, r->height);
    if (copyW == 0u || copyH == 0u) return;
    const UINT uvW = EpiVkNv12UvDim(copyW), uvH = EpiVkNv12UvDim(copyH);
    const UINT uvRowBytes = uvW * 2u;
    const bool whole = (r->mipLevels == 1u && r->arraySize == 1u && copyW == r->width && copyH == r->height);
    if (!EnsureImage(d, r, whole)) return;

    const UINT yPitch = EpiVkLinearPitch(copyW, 1u);
    const UINT yStrip = std::max<UINT>(1u, (UINT)(EPI_VK_STRIP_BYTES / yPitch));
    bool started = false;
    for (UINT y0 = 0; y0 < copyH; y0 += yStrip) {
        const UINT n = std::min(yStrip, copyH - y0);
        uint64_t off = 0;
        uint8_t* p = RingAlloc(d, (uint64_t)yPitch * n, 256u, &off);
        if (!p) return;
        CopyRows(p, yPitch, ySrc + (uint64_t)y0 * yStride, yStride, copyW, n);
        VkBufferImageCopy reg = {};
        reg.bufferOffset = off;
        reg.bufferRowLength = yPitch;
        reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, layer, 1u };
        reg.imageOffset = { 0, (int32_t)y0, 0 };
        reg.imageExtent = { copyW, n, 1u };
        if (!started) { if (!BeginTransfer(d, &r->b.use, nullptr)) return; started = true; }
        else { EndRendering(d); if (!EnsureCmd(d)) return; }
        Touch(d, r->b, true);
        d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    }

    const UINT uvPitch = EpiVkLinearPitch(uvRowBytes, 2u);
    const UINT uvStrip = std::max<UINT>(1u, (UINT)(EPI_VK_STRIP_BYTES / uvPitch));
    for (UINT y0 = 0; y0 < uvH; y0 += uvStrip) {
        const UINT n = std::min(uvStrip, uvH - y0);
        uint64_t off = 0;
        uint8_t* p = RingAlloc(d, (uint64_t)uvPitch * n, 256u, &off);
        if (!p) return;
        CopyRows(p, uvPitch, uvSrc + (uint64_t)y0 * uvStride, uvStride, uvRowBytes, n);
        VkBufferImageCopy reg = {};
        reg.bufferOffset = off;
        reg.bufferRowLength = uvPitch / 2u;
        reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, layer, 1u };
        reg.imageOffset = { 0, (int32_t)y0, 0 };
        reg.imageExtent = { uvW, n, 1u };
        if (!started) { if (!BeginTransfer(d, &r->b.use, nullptr)) return; started = true; }
        else { EndRendering(d); if (!EnsureCmd(d)) return; }
        Touch(d, r->b, true);
        d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    }
    ImageWritten(r);
}

static void UploadTexture(EpiVkDevice* d, EpiVkResource* r, UINT sub, const D3D10_DDI_BOX* box, const void* data,
                          UINT srcRowPitch, UINT srcSlicePitch)
{
    const UINT mip = sub % r->mipLevels, layer = sub / r->mipLevels;
    if (!data || layer >= r->arraySize || r->samples > 1u) return;
    if (r->isNv12) {
        const UINT mw = EpiVkMipDim(r->width, mip), mh = EpiVkMipDim(r->height, mip);
        D3D10_DDI_BOX a = { 0, 0, 0, (LONG)mw, (LONG)mh, 1 };
        if (box) a = *box;
        if (a.right <= a.left || a.bottom <= a.top || a.back <= a.front) return;
        const UINT bx = (UINT)a.left, by = (UINT)a.top;
        const UINT bw = std::min<UINT>((UINT)(a.right - a.left), mw - bx);
        const UINT bh = std::min<UINT>((UINT)(a.bottom - a.top), mh - by);
        const UINT uvX = bx / 2u, uvY = by / 2u;
        const UINT uvW = EpiVkNv12UvDim(bw), uvH = EpiVkNv12UvDim(bh);
        const UINT uvRowBytes = uvW * 2u;
        const UINT rowPitch = srcRowPitch ? srcRowPitch : bw;
        const uint8_t* ySrc = static_cast<const uint8_t*>(data);
        const uint8_t* uvSrc = ySrc + (uint64_t)rowPitch * bh;

        if (r->isStaging) {
            EpiVkStore& st = r->b.store;
            if (r->b.lastUse > d->completed) EnsureSerialDone(d, r->b.lastUse, "update staging nv12");
            if (d->deviceLost || !st.map) return;
            const EpiVkLinearSub l = EpiVkNv12LinearSubresource(r->width, r->height, r->mipLevels, sub);
            CopyRows(st.map + l.offset + (uint64_t)by * l.rowPitch + bx, l.rowPitch, ySrc, rowPitch, bw, bh);
            CopyRows(st.map + l.offset + EpiVkNv12UvOffset(l.rowPitch, mh) + (uint64_t)uvY * l.rowPitch + uvX * 2u,
                     l.rowPitch, uvSrc, rowPitch, uvRowBytes, uvH);
            return;
        }
        const bool whole = r->mipLevels == 1u && r->arraySize == 1u && bx == 0 && by == 0 && bw == mw && bh == mh;
        if (!EnsureImage(d, r, whole)) return;

        // Upload Y plane
        const UINT yPitch = EpiVkLinearPitch(bw, 1u);
        const UINT yStrip = std::max<UINT>(1u, (UINT)(EPI_VK_STRIP_BYTES / yPitch));
        bool started = false;
        for (UINT y0 = 0; y0 < bh; y0 += yStrip) {
            const UINT n = std::min(yStrip, bh - y0);
            uint64_t off = 0;
            uint8_t* p = RingAlloc(d, (uint64_t)yPitch * n, 256u, &off);
            if (!p) return;
            CopyRows(p, yPitch, ySrc + (uint64_t)y0 * rowPitch, rowPitch, bw, n);
            VkBufferImageCopy reg = {};
            reg.bufferOffset = off;
            reg.bufferRowLength = yPitch;
            reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
            reg.imageOffset = { (int32_t)bx, (int32_t)(by + y0), 0 };
            reg.imageExtent = { bw, n, 1 };
            if (!started) { if (!BeginTransfer(d, &r->b.use, nullptr)) return; started = true; }
            else { EndRendering(d); if (!EnsureCmd(d)) return; }
            Touch(d, r->b, true);
            d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        }
        // Upload UV plane
        const UINT uvPitch = EpiVkLinearPitch(uvRowBytes, 2u);
        const UINT uvStrip = std::max<UINT>(1u, (UINT)(EPI_VK_STRIP_BYTES / uvPitch));
        for (UINT y0 = 0; y0 < uvH; y0 += uvStrip) {
            const UINT n = std::min(uvStrip, uvH - y0);
            uint64_t off = 0;
            uint8_t* p = RingAlloc(d, (uint64_t)uvPitch * n, 256u, &off);
            if (!p) return;
            CopyRows(p, uvPitch, uvSrc + (uint64_t)y0 * rowPitch, rowPitch, uvRowBytes, n);
            VkBufferImageCopy reg = {};
            reg.bufferOffset = off;
            reg.bufferRowLength = uvPitch / 2u;
            reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
            reg.imageOffset = { (int32_t)uvX, (int32_t)(uvY + y0), 0 };
            reg.imageExtent = { uvW, n, 1 };
            if (!started) { if (!BeginTransfer(d, &r->b.use, nullptr)) return; started = true; }
            else { EndRendering(d); if (!EnsureCmd(d)) return; }
            Touch(d, r->b, true);
            d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, r->b.nv12UvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        }
        ImageWritten(r);
        return;
    }
    const EpiVkFormatInfo& f = r->fmtInfo;
    const UINT mw = EpiVkMipDim(r->width, mip), mh = EpiVkMipDim(r->height, mip), md = MipDepth(r, mip);
    D3D10_DDI_BOX a = { 0, 0, 0, (LONG)mw, (LONG)mh, (LONG)md };
    if (box) a = *box;
    if (a.right <= a.left || a.bottom <= a.top || a.back <= a.front) return;
    const UINT rowBytes = ((UINT)(a.right - a.left) + f.blockW - 1u) / f.blockW * f.blockBytes;
    const UINT rows = ((UINT)(a.bottom - a.top) + f.blockH - 1u) / f.blockH;
    const UINT slices = (UINT)(a.back - a.front);
    const UINT rowPitch = srcRowPitch ? srcRowPitch : rowBytes;
    const uint8_t* src = static_cast<const uint8_t*>(data);

    if (r->isStaging) {
        EpiVkStore& st = r->b.store;
        if (r->b.lastUse > d->completed) EnsureSerialDone(d, r->b.lastUse, "update staging");
        if (d->deviceLost || !st.map) return;
        const EpiVkLinearSub l = EpiVkLinearSubresource(LinearDesc(r), sub);
        for (UINT z = 0; z < slices; ++z) {
            uint8_t* dst = st.map + l.offset + (uint64_t)((UINT)a.front + z) * l.slicePitch +
                           (uint64_t)((UINT)a.top / f.blockH) * l.rowPitch + (uint64_t)((UINT)a.left / f.blockW) * f.blockBytes;
            CopyRows(dst, l.rowPitch, src + EpiVkSourceOffset(z, 0, rowPitch, srcSlicePitch, rows), rowPitch, rowBytes, rows);
        }
        return;
    }

    const bool whole = r->mipLevels == 1u && r->arraySize == 1u && a.left == 0 && a.top == 0 && a.front == 0 &&
                       (UINT)a.right >= mw && (UINT)a.bottom >= mh && (UINT)a.back >= md;
    if (!EnsureImage(d, r, whole)) return;
    const UINT pitch = EpiVkLinearPitch(rowBytes, f.blockBytes);
    const UINT stripRows = std::max<UINT>(1u, (UINT)(EPI_VK_STRIP_BYTES / pitch));
    for (UINT z = 0; z < slices; ++z) {
        for (UINT y0 = 0; y0 < rows; y0 += stripRows) {
            const UINT n = std::min(stripRows, rows - y0);
            uint64_t off = 0;
            uint8_t* p = RingAlloc(d, (uint64_t)pitch * n, EpiVkLinearAlign(f.blockBytes), &off);
            if (!p) return;
            CopyRows(p, pitch, src + EpiVkSourceOffset(z, y0, rowPitch, srcSlicePitch, rows), rowPitch, rowBytes, n);
            VkBufferImageCopy reg = {};
            reg.bufferOffset = off;
            reg.bufferRowLength = PitchToTexels(f, pitch);
            reg.imageSubresource = { BufferAspect(f), mip, layer, 1 };
            reg.imageOffset = { (int32_t)a.left, (int32_t)((UINT)a.top + y0 * f.blockH), (int32_t)((UINT)a.front + z) };
            // Blocks at the edge of a mip level reach beyond it, the extent does not.
            reg.imageExtent = { std::min<UINT>((UINT)(a.right - a.left), mw - (UINT)a.left),
                                std::min<UINT>(n * f.blockH, mh - (UINT)reg.imageOffset.y), 1 };
            // Strips do not overlap, so only the first one has to wait for earlier commands.
            if (z == 0 && y0 == 0) {
                if (!BeginTransfer(d, &r->b.use, nullptr)) return;
            } else {
                EndRendering(d);
                if (!EnsureCmd(d)) return;
            }
            Touch(d, r->b, true);
            d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, r->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        }
    }
    ImageWritten(r);
}
