// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - D3D11.2 Tiled Resources Tier 1 (sparse buffers, textures, tile pools).
// Part of epiumd_vk_dev.cpp.

// ---- Tile Pool ----

static std::shared_ptr<EpiVkPoolMem> MakePoolMem(EpiVkDevice* d, VkDeviceMemory mem, uint64_t bytes)
{
    return std::shared_ptr<EpiVkPoolMem>(
        new EpiVkPoolMem{ mem, bytes },
        [d](EpiVkPoolMem* pm) {
            if (!pm) return;
            if (d && pm->mem != VK_NULL_HANDLE) {
                Discard(d, VK_OBJECT_TYPE_DEVICE_MEMORY, pm->mem, pm->bytes);
            }
            delete pm;
        });
}

static bool GrowTilePool(EpiVkDevice* d, EpiVkResource* r, uint32_t newTiles)
{
    if (!r || !r->isTilePool || !r->tiled) return false;
    EpiVkTiledState& ts = *r->tiled;
    const uint32_t curTiles = (uint32_t)ts.poolTiles.size();
    if (newTiles <= curTiles) return true;

    const uint32_t addTiles = newTiles - curTiles;
    const uint64_t addBytes = (uint64_t)addTiles * EPI_VK_TILE_BYTES;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = addBytes;
    mai.memoryTypeIndex = d->sparseMemTypeIndex;

    VkDeviceMemory mem = VK_NULL_HANDLE;
    const VkResult vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &mem);
    if (vr != VK_SUCCESS || mem == VK_NULL_HANDLE) {
        EpiVkLog("GrowTilePool(%u -> %u tiles, %llu B) -> %d", curTiles, newTiles, (unsigned long long)addBytes, (int)vr);
        return false;
    }

    std::shared_ptr<EpiVkPoolMem> owner = MakePoolMem(d, mem, addBytes);
    ts.poolChunks.push_back({ owner, curTiles, addTiles });
    ts.poolTiles.reserve(newTiles);
    for (uint32_t i = 0; i < addTiles; ++i) {
        ts.poolTiles.push_back({ owner, (uint64_t)i * EPI_VK_TILE_BYTES });
    }
    r->b.store.bytes = (uint64_t)newTiles * EPI_VK_TILE_BYTES;
    r->width = (UINT)std::min<uint64_t>(r->b.store.bytes, 0xFFFFFFFFULL);
    return true;
}

static bool CreateTilePool(EpiVkDevice* d, EpiVkResource* r)
{
    r->tiled = std::make_unique<EpiVkTiledState>();
    r->b.store = EpiVkStore();
    r->b.store.bytes = 0;
    const uint32_t initTiles = (uint32_t)((uint64_t)r->width / EPI_VK_TILE_BYTES);
    if (initTiles > 0u && !GrowTilePool(d, r, initTiles)) return false;
    return true;
}

// ---- Tiled Buffer & Tiled Image Layout ----

static bool CreateTiledBuffer(EpiVkDevice* d, EpiVkResource* r)
{
    if (!d->hasSparseBinding) {
        EpiVkLog("CreateTiledBuffer refused: Vulkan sparseBinding unavailable");
        return false;
    }
    const uint64_t rawBytes = std::max<uint64_t>(r->width, EPI_VK_TILE_BYTES);
    const uint64_t alignedBytes = EpiVkAlignUp(rawBytes, EPI_VK_TILE_BYTES);

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT;
    if (d->hasSparseResidencyBuffer) bci.flags |= VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    if (d->hasSparseResidencyAliased) bci.flags |= VK_BUFFER_CREATE_SPARSE_ALIASED_BIT;
    bci.size = alignedBytes;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (d->hasXfb) {
        bci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    }
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    const VkResult vr = d->vk.CreateBuffer(d->dev, &bci, nullptr, &buf);
    if (vr != VK_SUCCESS || buf == VK_NULL_HANDLE) {
        EpiVkLog("CreateTiledBuffer(%llu B) -> %d", (unsigned long long)alignedBytes, (int)vr);
        return false;
    }

    r->b.store = EpiVkStore();
    r->b.store.buf = buf;
    r->b.store.offset = 0;
    r->b.store.bytes = rawBytes;
    r->b.store.sliceBytes = alignedBytes;
    r->b.store.map = nullptr;

    r->tiled = std::make_unique<EpiVkTiledState>();
    r->tiled->totalTiles = (uint32_t)(alignedBytes / EPI_VK_TILE_BYTES);
    r->tiled->tileMap.assign(r->tiled->totalTiles, EpiVkTileBinding{});
    return true;
}

static bool InitTiledImageLayout(EpiVkDevice* d, EpiVkResource* r)
{
    r->tiled = std::make_unique<EpiVkTiledState>();
    EpiVkTiledState& ts = *r->tiled;

    uint32_t reqCount = 0;
    d->vk.GetImageSparseMemoryRequirements(d->dev, r->b.img, &reqCount, nullptr);
    VkSparseImageMemoryRequirements chosen = {};
    bool found = false;
    if (reqCount > 0) {
        std::vector<VkSparseImageMemoryRequirements> reqs(reqCount);
        d->vk.GetImageSparseMemoryRequirements(d->dev, r->b.img, &reqCount, reqs.data());
        for (const auto& req : reqs) {
            if (req.formatProperties.aspectMask & BufferAspect(r->fmtInfo)) {
                chosen = req;
                found = true;
                break;
            }
        }
        if (!found) {
            chosen = reqs[0];
            found = true;
        }
    }

    const VkExtent3D defTile = EpiVkDefaultTileExtent2D(r->fmtInfo, r->samples);
    if (found && chosen.formatProperties.imageGranularity.width > 0 && chosen.formatProperties.imageGranularity.height > 0) {
        ts.tileGranularity = chosen.formatProperties.imageGranularity;
        if (ts.tileGranularity.depth == 0) ts.tileGranularity.depth = 1u;
        ts.mipTailFirstLod = std::min<uint32_t>(chosen.imageMipTailFirstLod, r->mipLevels);
        ts.mipTailSize = chosen.imageMipTailSize;
        ts.mipTailOffset = chosen.imageMipTailOffset;
        ts.mipTailStride = chosen.imageMipTailStride;
        ts.singleMipTail = (chosen.formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;
    } else {
        ts.tileGranularity = defTile;
        ts.mipTailFirstLod = r->mipLevels;
        ts.mipTailSize = 0;
        ts.mipTailOffset = 0;
        ts.mipTailStride = 0;
        ts.singleMipTail = false;
    }

    ts.packedTilesPerSlice = (ts.mipTailFirstLod < r->mipLevels)
        ? std::max<uint32_t>(1u, (uint32_t)((ts.mipTailSize + EPI_VK_TILE_BYTES - 1ULL) / EPI_VK_TILE_BYTES))
        : 0u;

    const uint32_t totalSubs = r->mipLevels * r->arraySize;
    ts.subresourceFirstTile.assign(totalSubs, 0u);
    ts.packedFirstTile.assign(r->arraySize, 0u);

    uint32_t cursor = 0u;
    for (uint32_t layer = 0u; layer < r->arraySize; ++layer) {
        for (uint32_t mip = 0u; mip < ts.mipTailFirstLod; ++mip) {
            const uint32_t sub = layer * r->mipLevels + mip;
            ts.subresourceFirstTile[sub] = cursor;
            const EpiVkTileDims3D td = EpiVkCalcMipTileDims(
                r->width, r->height, r->dim == D3D10DDIRESOURCE_TEXTURE3D ? r->depth : 1u, mip,
                ts.tileGranularity.width, ts.tileGranularity.height, ts.tileGranularity.depth);
            cursor += td.x * td.y * td.z;
        }
        if (ts.packedTilesPerSlice > 0u) {
            if (ts.singleMipTail && layer > 0u) {
                ts.packedFirstTile[layer] = ts.packedFirstTile[0];
            } else {
                ts.packedFirstTile[layer] = cursor;
                cursor += ts.packedTilesPerSlice;
            }
            for (uint32_t mip = ts.mipTailFirstLod; mip < r->mipLevels; ++mip) {
                ts.subresourceFirstTile[layer * r->mipLevels + mip] = ts.packedFirstTile[layer];
            }
        }
    }

    ts.totalTiles = cursor;
    ts.tileMap.assign(ts.totalTiles, EpiVkTileBinding{});
    return true;
}

static void ReleaseTiledResource(EpiVkDevice* d, EpiVkResource* r)
{
    if (!r) return;
    if (r->isTiled && r->isBuffer && r->b.store.buf != VK_NULL_HANDLE) {
        Discard(d, VK_OBJECT_TYPE_BUFFER, r->b.store.buf);
        r->b.store = EpiVkStore();
    }
    // Dropping poolChunks/poolTiles/tileMap releases shared_ptr<EpiVkPoolMem> references.
    // Any chunk still mapped by another tiled resource remains alive until unmapped or destroyed;
    // unreferenced chunks are deferred through Discard() in MakePoolMem's deleter.
    r->tiled.reset();
}

// ---- Tile Coordinate Expansion ----

struct EpiVkTileCoord {
    bool isPacked = false;
    uint32_t sub = 0;
    uint32_t mip = 0;
    uint32_t layer = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t z = 0;
    uint32_t linearIdx = 0;
};

static void SubresourceTileDims(const EpiVkResource* r, uint32_t mip, uint32_t& tx, uint32_t& ty, uint32_t& tz)
{
    const EpiVkTiledState& ts = *r->tiled;
    if (r->isBuffer) {
        tx = ts.totalTiles;
        ty = 1u;
        tz = 1u;
        return;
    }
    if (mip >= ts.mipTailFirstLod) {
        tx = ts.packedTilesPerSlice;
        ty = 1u;
        tz = 1u;
        return;
    }
    const EpiVkTileDims3D td = EpiVkCalcMipTileDims(
        r->width, r->height, r->dim == D3D10DDIRESOURCE_TEXTURE3D ? r->depth : 1u, mip,
        ts.tileGranularity.width, ts.tileGranularity.height, ts.tileGranularity.depth);
    tx = td.x;
    ty = td.y;
    tz = td.z;
}

static bool MakeTileCoord(const EpiVkResource* r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, EpiVkTileCoord& out)
{
    const EpiVkTiledState& ts = *r->tiled;
    if (r->isBuffer) {
        if (x >= ts.totalTiles) return false;
        out = { false, 0u, 0u, 0u, x, 0u, 0u, x };
        return true;
    }
    const uint32_t layer = sub / r->mipLevels;
    const uint32_t mip = sub % r->mipLevels;
    if (layer >= r->arraySize) return false;

    if (mip >= ts.mipTailFirstLod) {
        if (x >= ts.packedTilesPerSlice) return false;
        const uint32_t lin = ts.packedFirstTile[layer] + x;
        if (lin >= ts.totalTiles) return false;
        out = { true, sub, mip, layer, x, 0u, 0u, lin };
        return true;
    }

    uint32_t tx = 0, ty = 0, tz = 0;
    SubresourceTileDims(r, mip, tx, ty, tz);
    if (x >= tx || y >= ty || z >= tz) return false;
    const uint32_t lin = ts.subresourceFirstTile[sub] + (z * ty + y) * tx + x;
    if (lin >= ts.totalTiles) return false;
    out = { false, sub, mip, layer, x, y, z, lin };
    return true;
}

static void ExpandTileRegion(const EpiVkResource* r,
                             const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* start,
                             const D3DWDDM1_3DDI_TILE_REGION_SIZE* size,
                             std::vector<EpiVkTileCoord>& out)
{
    if (!r || !r->tiled || r->tiled->totalTiles == 0u) return;
    const EpiVkTiledState& ts = *r->tiled;

    if (!size) {
        // Whole resource in canonical tile order.
        if (r->isBuffer) {
            for (uint32_t i = 0u; i < ts.totalTiles; ++i) out.push_back({ false, 0u, 0u, 0u, i, 0u, 0u, i });
            return;
        }
        for (uint32_t layer = 0u; layer < r->arraySize; ++layer) {
            for (uint32_t mip = 0u; mip < ts.mipTailFirstLod; ++mip) {
                uint32_t tx = 0, ty = 0, tz = 0;
                SubresourceTileDims(r, mip, tx, ty, tz);
                const uint32_t sub = layer * r->mipLevels + mip;
                for (uint32_t z = 0u; z < tz; ++z) {
                    for (uint32_t y = 0u; y < ty; ++y) {
                        for (uint32_t x = 0u; x < tx; ++x) {
                            EpiVkTileCoord c;
                            if (MakeTileCoord(r, sub, x, y, z, c)) out.push_back(c);
                        }
                    }
                }
            }
            if (ts.packedTilesPerSlice > 0u && (!ts.singleMipTail || layer == 0u)) {
                const uint32_t sub = layer * r->mipLevels + ts.mipTailFirstLod;
                for (uint32_t x = 0u; x < ts.packedTilesPerSlice; ++x) {
                    EpiVkTileCoord c;
                    if (MakeTileCoord(r, sub, x, 0u, 0u, c)) out.push_back(c);
                }
            }
        }
        return;
    }

    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE st = start ? *start : D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE{};
    if (size->NumTiles == 0u) return;

    if (size->bUseBox) {
        const uint32_t w = std::max<uint32_t>(1u, size->Width);
        const uint32_t h = std::max<uint32_t>(1u, (uint32_t)size->Height);
        const uint32_t depth = std::max<uint32_t>(1u, (uint32_t)size->Depth);
        const bool is3d = r->dim == D3D10DDIRESOURCE_TEXTURE3D;
        for (uint32_t dz = 0u; dz < depth; ++dz) {
            const uint32_t sub = is3d ? st.Subresource : (st.Subresource + dz * r->mipLevels);
            const uint32_t cz = is3d ? (st.Z + dz) : st.Z;
            for (uint32_t dy = 0u; dy < h; ++dy) {
                for (uint32_t dx = 0u; dx < w; ++dx) {
                    EpiVkTileCoord c;
                    if (MakeTileCoord(r, sub, st.X + dx, st.Y + dy, cz, c)) out.push_back(c);
                }
            }
        }
        return;
    }

    // Linear traversal across x -> y -> z -> mips/array slices.
    if (r->isBuffer) {
        for (uint32_t i = 0u; i < size->NumTiles; ++i) {
            EpiVkTileCoord c;
            if (!MakeTileCoord(r, 0u, st.X + i, 0u, 0u, c)) break;
            out.push_back(c);
        }
        return;
    }

    uint32_t layer = st.Subresource / r->mipLevels;
    uint32_t mip = st.Subresource % r->mipLevels;
    uint32_t x = st.X, y = st.Y, z = st.Z;
    uint32_t remain = size->NumTiles;
    while (remain > 0u && layer < r->arraySize) {
        const bool inPacked = mip >= ts.mipTailFirstLod;
        uint32_t tx = 0, ty = 0, tz = 0;
        SubresourceTileDims(r, mip, tx, ty, tz);
        const uint32_t sub = layer * r->mipLevels + mip;

        if (x < tx && y < ty && z < tz) {
            EpiVkTileCoord c;
            if (MakeTileCoord(r, sub, x, y, z, c)) out.push_back(c);
            --remain;
            ++x;
            if (x >= tx) { x = 0u; ++y; }
            if (y >= ty) { y = 0u; ++z; }
            if (z < tz) continue;
        }
        x = y = z = 0u;
        if (!inPacked && (mip + 1u) < ts.mipTailFirstLod) {
            ++mip;
        } else if (!inPacked && ts.packedTilesPerSlice > 0u) {
            mip = ts.mipTailFirstLod;
        } else {
            ++layer;
            mip = 0u;
        }
    }
}

// ---- Sparse Queue Binding Helper ----

static void SubmitTileBindings(EpiVkDevice* d, EpiVkResource* r,
                               const std::vector<EpiVkTileCoord>& coords,
                               const std::vector<EpiVkTileBinding>& bindings)
{
    if (!d || !r || !r->tiled || coords.empty() || d->deviceLost || !d->hasSparseBinding) return;

    // Drain prior recorded and in-flight GPU work before mutating sparse page tables so no
    // in-flight draw/copy races with vkQueueBindSparse (which is not ordered with vkQueueSubmit).
    SubmitAndWait(d, "pre-sparse-bind");
    if (d->deviceLost) return;

    const EpiVkTiledState& ts = *r->tiled;
    std::vector<VkSparseMemoryBind> bufBinds;
    std::vector<VkSparseImageMemoryBind> imgBinds;
    std::vector<VkSparseMemoryBind> opaqueBinds;

    if (r->isBuffer) {
        bufBinds.reserve(coords.size());
        for (size_t i = 0; i < coords.size(); ++i) {
            const uint64_t resOff = (uint64_t)coords[i].x * EPI_VK_TILE_BYTES;
            const VkDeviceMemory mem = bindings[i].Mem();
            const uint64_t memOff = mem != VK_NULL_HANDLE ? bindings[i].offset : 0ULL;
            // Coalesce contiguous tiles with matching memory (or contiguous NULL unmaps).
            if (!bufBinds.empty()) {
                VkSparseMemoryBind& prev = bufBinds.back();
                const EpiVkSparseBufSpan prevSpan = {
                    prev.resourceOffset, prev.size, reinterpret_cast<uint64_t>(prev.memory), prev.memoryOffset
                };
                if (EpiVkCanCoalesceBufSpan(prevSpan, resOff, reinterpret_cast<uint64_t>(mem), memOff)) {
                    prev.size += EPI_VK_TILE_BYTES;
                    continue;
                }
            }
            VkSparseMemoryBind b = {};
            b.resourceOffset = resOff;
            b.size = EPI_VK_TILE_BYTES;
            b.memory = mem;
            b.memoryOffset = memOff;
            bufBinds.push_back(b);
        }
    } else {
        const VkImageAspectFlags aspect = BufferAspect(r->fmtInfo);
        for (size_t i = 0; i < coords.size(); ++i) {
            const EpiVkTileCoord& c = coords[i];
            const VkDeviceMemory mem = bindings[i].Mem();
            const uint64_t memOff = mem != VK_NULL_HANDLE ? bindings[i].offset : 0ULL;
            if (c.isPacked) {
                VkSparseMemoryBind ob = {};
                ob.resourceOffset = ts.mipTailOffset + (ts.singleMipTail ? 0ULL : (uint64_t)c.layer * ts.mipTailStride) +
                                    (uint64_t)c.x * EPI_VK_TILE_BYTES;
                ob.size = EPI_VK_TILE_BYTES;
                ob.memory = mem;
                ob.memoryOffset = memOff;
                opaqueBinds.push_back(ob);
            } else {
                const uint32_t mw = EpiVkMipDim(r->width, c.mip);
                const uint32_t mh = EpiVkMipDim(r->height, c.mip);
                const uint32_t md = MipDepth(r, c.mip);
                const uint32_t ox = c.x * ts.tileGranularity.width;
                const uint32_t oy = c.y * ts.tileGranularity.height;
                const uint32_t oz = c.z * ts.tileGranularity.depth;
                if (ox >= mw || oy >= mh || oz >= md) continue;
                VkSparseImageMemoryBind ib = {};
                ib.subresource = { aspect, c.mip, c.layer };
                ib.offset = { (int32_t)ox, (int32_t)oy, (int32_t)oz };
                ib.extent = {
                    std::min(ts.tileGranularity.width, mw - ox),
                    std::min(ts.tileGranularity.height, mh - oy),
                    std::min(ts.tileGranularity.depth, md - oz)
                };
                ib.memory = mem;
                ib.memoryOffset = memOff;
                imgBinds.push_back(ib);
            }
        }
    }

    VkSparseBufferMemoryBindInfo bufInfo = {};
    VkSparseImageMemoryBindInfo imgInfo = {};
    VkSparseImageOpaqueMemoryBindInfo opaqueInfo = {};
    VkBindSparseInfo bsi = { VK_STRUCTURE_TYPE_BIND_SPARSE_INFO };

    if (!bufBinds.empty()) {
        bufInfo.buffer = r->b.store.buf;
        bufInfo.bindCount = (uint32_t)bufBinds.size();
        bufInfo.pBinds = bufBinds.data();
        bsi.bufferBindCount = 1;
        bsi.pBufferBinds = &bufInfo;
    }
    if (!imgBinds.empty()) {
        imgInfo.image = r->b.img;
        imgInfo.bindCount = (uint32_t)imgBinds.size();
        imgInfo.pBinds = imgBinds.data();
        bsi.imageBindCount = 1;
        bsi.pImageBinds = &imgInfo;
    }
    if (!opaqueBinds.empty()) {
        opaqueInfo.image = r->b.img;
        opaqueInfo.bindCount = (uint32_t)opaqueBinds.size();
        opaqueInfo.pBinds = opaqueBinds.data();
        bsi.imageOpaqueBindCount = 1;
        bsi.pImageOpaqueBinds = &opaqueInfo;
    }

    if (bsi.bufferBindCount == 0 && bsi.imageBindCount == 0 && bsi.imageOpaqueBindCount == 0) return;

    if (d->sparseFence == VK_NULL_HANDLE) {
        const VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (d->vk.CreateFence(d->dev, &fci, nullptr, &d->sparseFence) != VK_SUCCESS) {
            d->sparseFence = VK_NULL_HANDLE;
        }
    }

    const uint64_t t0 = NowUs();
    const VkResult vr = d->vk.QueueBindSparse(d->queue, 1, &bsi, d->sparseFence);
    if (vr != VK_SUCCESS) {
        LoseDevice(d, "vkQueueBindSparse", vr, NowUs() - t0, true);
        return;
    }
    if (d->sparseFence != VK_NULL_HANDLE) {
        const VkResult wvr = d->vk.WaitForFences(d->dev, 1, &d->sparseFence, VK_TRUE, EPI_VK_WAIT_NS);
        if (wvr != VK_SUCCESS) {
            LoseDevice(d, "vkQueueBindSparse wait", wvr, NowUs() - t0, true);
            return;
        }
        (void)d->vk.ResetFences(d->dev, 1, &d->sparseFence);
    } else if (d->vk.DeviceWaitIdle) {
        (void)d->vk.DeviceWaitIdle(d->dev);
    }
}

// ---- D3D11.2 / FL 12_0 Tiled Resources Tier 2 DDI Callbacks ----

static void APIENTRY VkUpdateTileMappings(
    D3D10DDI_HDEVICE hDev,
    D3D10DDI_HRESOURCE hTiledResource,
    UINT numRegions,
    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* pStartCoords,
    const D3DWDDM1_3DDI_TILE_REGION_SIZE* pRegionSizes,
    D3D10DDI_HRESOURCE hTilePool,
    UINT numRanges,
    const UINT* pRangeFlags,
    const UINT* pTilePoolStartOffsets,
    const UINT* pRangeTileCounts,
    UINT /*flags*/)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hTiledResource);
    EpiVkResource* pool = Res(hTilePool);
    if (!d || !r || !r->isTiled || !r->tiled || d->deviceLost) return;

    std::vector<EpiVkTileCoord> allCoords;
    if (numRegions == 0u || (!pStartCoords && !pRegionSizes)) {
        ExpandTileRegion(r, nullptr, nullptr, allCoords);
    } else {
        const D3DWDDM1_3DDI_TILE_REGION_SIZE singleTile = { 1u, FALSE, 1u, 1u, 1u };
        for (UINT i = 0u; i < numRegions; ++i) {
            ExpandTileRegion(r,
                             pStartCoords ? &pStartCoords[i] : nullptr,
                             pRegionSizes ? &pRegionSizes[i] : &singleTile,
                             allCoords);
        }
    }
    if (allCoords.empty()) return;

    const bool hasPool = pool && pool->isTilePool && pool->tiled;
    const uint32_t effectiveRanges = numRanges ? numRanges : 1u;
    std::vector<EpiVkTileCoord> applyCoords;
    std::vector<EpiVkTileBinding> applyBinds;
    // Retain replaced pool chunk refs until after fenced vkQueueBindSparse unbinds them.
    std::vector<std::shared_ptr<EpiVkPoolMem>> replacedRefs;
    applyCoords.reserve(allCoords.size());
    applyBinds.reserve(allCoords.size());

    size_t dstCursor = 0;
    for (UINT ri = 0u; ri < effectiveRanges && dstCursor < allCoords.size(); ++ri) {
        const UINT rflags = pRangeFlags ? pRangeFlags[ri] : 0u;
        const UINT rcount = pRangeTileCounts ? pRangeTileCounts[ri] : (UINT)(allCoords.size() - dstCursor);
        const UINT poolStart = pTilePoolStartOffsets ? pTilePoolStartOffsets[ri] : 0u;
        const bool isSkip = (rflags & D3DWDDM_1_3DDI_TILE_RANGE_SKIP) != 0u;
        const bool isNull = !hasPool || ((rflags & D3DWDDM_1_3DDI_TILE_RANGE_NULL) != 0u);
        const bool isReuse = (rflags & D3DWDDM_1_3DDI_TILE_RANGE_REUSE_SINGLE_TILE) != 0u;

        for (UINT k = 0u; k < rcount && dstCursor < allCoords.size(); ++k, ++dstCursor) {
            if (isSkip) continue;
            EpiVkTileBinding bind = {};
            if (!isNull) {
                const uint32_t tileIdx = isReuse ? poolStart : (poolStart + k);
                if (tileIdx < pool->tiled->poolTiles.size()) {
                    bind.owner = pool->tiled->poolTiles[tileIdx].owner;
                    bind.offset = pool->tiled->poolTiles[tileIdx].offset;
                }
            }
            const EpiVkTileCoord& c = allCoords[dstCursor];
            if (c.linearIdx < r->tiled->tileMap.size()) {
                if (r->tiled->tileMap[c.linearIdx].owner) {
                    replacedRefs.push_back(std::move(r->tiled->tileMap[c.linearIdx].owner));
                }
                r->tiled->tileMap[c.linearIdx] = bind;
            }
            applyCoords.push_back(c);
            applyBinds.push_back(bind);
        }
    }

    SubmitTileBindings(d, r, applyCoords, applyBinds);
}

static void APIENTRY VkCopyTileMappings(
    D3D10DDI_HDEVICE hDev,
    D3D10DDI_HRESOURCE hDestTiledResource,
    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* pDestStartCoord,
    D3D10DDI_HRESOURCE hSourceTiledResource,
    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* pSourceStartCoord,
    const D3DWDDM1_3DDI_TILE_REGION_SIZE* pTileRegionSize,
    UINT /*flags*/)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDestTiledResource);
    EpiVkResource* src = Res(hSourceTiledResource);
    if (!d || !dst || !src || !dst->isTiled || !src->isTiled || !dst->tiled || !src->tiled || d->deviceLost) return;

    std::vector<EpiVkTileCoord> srcCoords, dstCoords;
    ExpandTileRegion(src, pSourceStartCoord, pTileRegionSize, srcCoords);
    ExpandTileRegion(dst, pDestStartCoord, pTileRegionSize, dstCoords);
    const size_t n = std::min(srcCoords.size(), dstCoords.size());
    if (n == 0) return;

    std::vector<EpiVkTileCoord> applyCoords;
    std::vector<EpiVkTileBinding> applyBinds;
    std::vector<std::shared_ptr<EpiVkPoolMem>> replacedRefs;
    applyCoords.reserve(n);
    applyBinds.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const EpiVkTileCoord& sc = srcCoords[i];
        const EpiVkTileCoord& dc = dstCoords[i];
        EpiVkTileBinding bind = {};
        if (sc.linearIdx < src->tiled->tileMap.size()) bind = src->tiled->tileMap[sc.linearIdx];
        if (dc.linearIdx < dst->tiled->tileMap.size()) {
            if (dst->tiled->tileMap[dc.linearIdx].owner) {
                replacedRefs.push_back(std::move(dst->tiled->tileMap[dc.linearIdx].owner));
            }
            dst->tiled->tileMap[dc.linearIdx] = bind;
        }
        applyCoords.push_back(dc);
        applyBinds.push_back(bind);
    }

    SubmitTileBindings(d, dst, applyCoords, applyBinds);
}

static void APIENTRY VkCopyTiles(
    D3D10DDI_HDEVICE hDev,
    D3D10DDI_HRESOURCE hTiledResource,
    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* pStartCoord,
    const D3DWDDM1_3DDI_TILE_REGION_SIZE* pRegionSize,
    D3D10DDI_HRESOURCE hBuffer,
    UINT64 bufOffset,
    UINT flags)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* tiled = Res(hTiledResource);
    EpiVkResource* buf = Res(hBuffer);
    if (!d || !tiled || !buf || !tiled->isTiled || !tiled->tiled || !buf->isBuffer || d->deviceLost || PredicateSkips(d)) return;

    const bool toTiled = (flags & D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE) != 0u;
    const bool fromTiled = (flags & D3DWDDM1_3DDI_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER) != 0u;
    if (!toTiled && !fromTiled) return;

    std::vector<EpiVkTileCoord> coords;
    ExpandTileRegion(tiled, pStartCoord, pRegionSize, coords);
    if (coords.empty()) return;

    ++d->cntCopies;
    if (tiled->isBuffer) {
        EpiVkResource* dst = toTiled ? tiled : buf;
        EpiVkResource* src = toTiled ? buf : tiled;
        if (!PrepareCopy(d, dst, src, false)) return;

        std::vector<VkBufferCopy> copies;
        copies.reserve(coords.size());
        uint64_t curBuf = bufOffset;
        for (const EpiVkTileCoord& c : coords) {
            const uint64_t tileOff = (uint64_t)c.x * EPI_VK_TILE_BYTES;
            if (tileOff >= tiled->b.store.bytes || curBuf >= buf->b.store.bytes) break;
            const uint64_t bytes = std::min({ EPI_VK_TILE_BYTES, tiled->b.store.bytes - tileOff, buf->b.store.bytes - curBuf });
            if (bytes == 0) break;
            VkBufferCopy bc = {};
            bc.srcOffset = toTiled ? (buf->b.store.offset + curBuf) : (tiled->b.store.offset + tileOff);
            bc.dstOffset = toTiled ? (tiled->b.store.offset + tileOff) : (buf->b.store.offset + curBuf);
            bc.size = bytes;
            if (!copies.empty() &&
                copies.back().srcOffset + copies.back().size == bc.srcOffset &&
                copies.back().dstOffset + copies.back().size == bc.dstOffset) {
                copies.back().size += bytes;
            } else {
                copies.push_back(bc);
            }
            curBuf += bytes;
        }
        if (!copies.empty()) {
            d->vk.CmdCopyBuffer(d->cmd, src->b.store.buf, dst->b.store.buf, (uint32_t)copies.size(), copies.data());
        }
        return;
    }

    // Tiled 2D texture <-> linear buffer.
    if (!EnsureImage(d, tiled, false)) return;
    EpiVkResource* dst = toTiled ? tiled : buf;
    EpiVkResource* src = toTiled ? buf : tiled;
    if (!PrepareCopy(d, dst, src, false)) return;

    const EpiVkTiledState& ts = *tiled->tiled;
    const EpiVkFormatInfo& f = tiled->fmtInfo;
    const VkImageAspectFlags aspect = BufferAspect(f);
    std::vector<VkBufferImageCopy> regs;
    regs.reserve(coords.size());
    uint64_t curBuf = bufOffset;

    for (const EpiVkTileCoord& c : coords) {
        if (c.isPacked) {
            curBuf += EPI_VK_TILE_BYTES;
            continue;
        }
        const uint32_t mw = EpiVkMipDim(tiled->width, c.mip);
        const uint32_t mh = EpiVkMipDim(tiled->height, c.mip);
        const uint32_t md = MipDepth(tiled, c.mip);
        const uint32_t ox = c.x * ts.tileGranularity.width;
        const uint32_t oy = c.y * ts.tileGranularity.height;
        const uint32_t oz = c.z * ts.tileGranularity.depth;
        if (ox >= mw || oy >= mh || oz >= md) continue;

        const uint32_t ew = std::min(ts.tileGranularity.width, mw - ox);
        const uint32_t eh = std::min(ts.tileGranularity.height, mh - oy);
        const uint32_t ed = std::min(ts.tileGranularity.depth, md - oz);
        const uint64_t tileBytes = (uint64_t)((ew + f.blockW - 1u) / f.blockW) *
                                   (uint64_t)((eh + f.blockH - 1u) / f.blockH) *
                                   (uint64_t)ed * f.blockBytes;
        if (curBuf + tileBytes > buf->b.store.bytes) break;

        VkBufferImageCopy reg = {};
        reg.bufferOffset = buf->b.store.offset + curBuf;
        reg.bufferRowLength = 0;   // tightly packed rows of width `ew`
        reg.bufferImageHeight = 0;
        reg.imageSubresource = { aspect, c.mip, c.layer, 1 };
        reg.imageOffset = { (int32_t)ox, (int32_t)oy, (int32_t)oz };
        reg.imageExtent = { ew, eh, ed };
        regs.push_back(reg);
        curBuf += tileBytes;
    }

    if (!regs.empty()) {
        if (toTiled) {
            d->vk.CmdCopyBufferToImage(d->cmd, buf->b.store.buf, tiled->b.img, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)regs.size(), regs.data());
            ImageWritten(tiled);
        } else {
            d->vk.CmdCopyImageToBuffer(d->cmd, tiled->b.img, VK_IMAGE_LAYOUT_GENERAL, buf->b.store.buf, (uint32_t)regs.size(), regs.data());
        }
    }
}

static void APIENTRY VkUpdateTiles(
    D3D10DDI_HDEVICE hDev,
    D3D10DDI_HRESOURCE hDestTiledResource,
    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE* pDestStartCoord,
    const D3DWDDM1_3DDI_TILE_REGION_SIZE* pDestRegionSize,
    const VOID* pSourceTileData,
    UINT /*flags*/)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* dst = Res(hDestTiledResource);
    if (!d || !dst || !dst->isTiled || !dst->tiled || !pSourceTileData || d->deviceLost || PredicateSkips(d)) return;

    std::vector<EpiVkTileCoord> coords;
    ExpandTileRegion(dst, pDestStartCoord, pDestRegionSize, coords);
    if (coords.empty()) return;

    ++d->cntCopies;
    const uint8_t* srcBytes = static_cast<const uint8_t*>(pSourceTileData);

    if (dst->isBuffer) {
        bool first = true;
        for (const EpiVkTileCoord& c : coords) {
            const uint64_t dstOff = (uint64_t)c.x * EPI_VK_TILE_BYTES;
            if (dstOff >= dst->b.store.bytes) break;
            const uint64_t bytes = std::min(EPI_VK_TILE_BYTES, dst->b.store.bytes - dstOff);
            uint64_t roff = 0;
            uint8_t* p = RingAlloc(d, bytes, 64u, &roff);
            if (!p) return;
            memcpy(p, srcBytes, (size_t)bytes);
            if (first) {
                if (!BeginTransfer(d, &dst->b.use, nullptr)) return;
                first = false;
            } else {
                EndRendering(d);
                if (!EnsureCmd(d)) return;
            }
            Touch(d, dst->b, true);
            const VkBufferCopy bc = { roff, dst->b.store.offset + dstOff, bytes };
            d->vk.CmdCopyBuffer(d->cmd, d->ring.buf, dst->b.store.buf, 1, &bc);
            srcBytes += bytes;
        }
        return;
    }

    if (!EnsureImage(d, dst, false)) return;
    const EpiVkTiledState& ts = *dst->tiled;
    const EpiVkFormatInfo& f = dst->fmtInfo;
    const VkImageAspectFlags aspect = BufferAspect(f);
    const uint64_t align = EpiVkLinearAlign(f.blockBytes);
    bool first = true;

    for (const EpiVkTileCoord& c : coords) {
        if (c.isPacked) {
            srcBytes += EPI_VK_TILE_BYTES;
            continue;
        }
        const uint32_t mw = EpiVkMipDim(dst->width, c.mip);
        const uint32_t mh = EpiVkMipDim(dst->height, c.mip);
        const uint32_t md = MipDepth(dst, c.mip);
        const uint32_t ox = c.x * ts.tileGranularity.width;
        const uint32_t oy = c.y * ts.tileGranularity.height;
        const uint32_t oz = c.z * ts.tileGranularity.depth;
        if (ox >= mw || oy >= mh || oz >= md) continue;

        const uint32_t ew = std::min(ts.tileGranularity.width, mw - ox);
        const uint32_t eh = std::min(ts.tileGranularity.height, mh - oy);
        const uint32_t ed = std::min(ts.tileGranularity.depth, md - oz);
        const uint64_t tileBytes = (uint64_t)((ew + f.blockW - 1u) / f.blockW) *
                                   (uint64_t)((eh + f.blockH - 1u) / f.blockH) *
                                   (uint64_t)ed * f.blockBytes;
        uint64_t roff = 0;
        uint8_t* p = RingAlloc(d, tileBytes, align, &roff);
        if (!p) return;
        memcpy(p, srcBytes, (size_t)tileBytes);
        if (first) {
            if (!BeginTransfer(d, &dst->b.use, nullptr)) return;
            first = false;
        } else {
            EndRendering(d);
            if (!EnsureCmd(d)) return;
        }
        Touch(d, dst->b, true);
        VkBufferImageCopy reg = {};
        reg.bufferOffset = roff;
        reg.bufferRowLength = 0;
        reg.bufferImageHeight = 0;
        reg.imageSubresource = { aspect, c.mip, c.layer, 1 };
        reg.imageOffset = { (int32_t)ox, (int32_t)oy, (int32_t)oz };
        reg.imageExtent = { ew, eh, ed };
        d->vk.CmdCopyBufferToImage(d->cmd, d->ring.buf, dst->b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        srcBytes += tileBytes;
    }
    ImageWritten(dst);
}

static void APIENTRY VkTiledResourceBarrier(
    D3D10DDI_HDEVICE hDev,
    D3D11DDI_HANDLETYPE /*beforeType*/,
    VOID* /*hBefore*/,
    D3D11DDI_HANDLETYPE /*afterType*/,
    VOID* /*hAfter*/)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d || d->deviceLost) return;
    EndRendering(d);
    if (!EnsureCmd(d)) return;

    VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;

    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    d->vk.CmdPipelineBarrier2(d->cmd, &dep);
    ++d->epoch;
}

static void APIENTRY VkGetMipPacking(
    D3D10DDI_HDEVICE /*hDev*/,
    D3D10DDI_HRESOURCE hTiledResource,
    UINT* pNumPackedMips,
    UINT* pNumTilesForPackedMips)
{
    const EpiVkResource* r = Res(hTiledResource);
    UINT numPacked = 0u, numTiles = 0u;
    if (r && r->isTiled && !r->isBuffer && r->tiled && r->tiled->mipTailFirstLod < r->mipLevels) {
        numPacked = r->mipLevels - r->tiled->mipTailFirstLod;
        numTiles = r->tiled->packedTilesPerSlice;
    }
    if (pNumPackedMips) *pNumPackedMips = numPacked;
    if (pNumTilesForPackedMips) *pNumTilesForPackedMips = numTiles;
}

static void APIENTRY VkResizeTilePool(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hTilePool, UINT64 newSizeInBytes)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hTilePool);
    if (!d || !r || !r->isTilePool || !r->tiled || d->deviceLost) return;

    const uint32_t newTiles = (uint32_t)(newSizeInBytes / EPI_VK_TILE_BYTES);
    EpiVkTiledState& ts = *r->tiled;
    const uint32_t curTiles = (uint32_t)ts.poolTiles.size();

    if (newTiles > curTiles) {
        if (!GrowTilePool(d, r, newTiles)) {
            SetError(d, E_OUTOFMEMORY);
        }
        return;
    }
    if (newTiles < curTiles) {
        ts.poolTiles.resize(newTiles);
        while (!ts.poolChunks.empty() && ts.poolChunks.back().firstTile >= newTiles) {
            // Releasing chunk.owner drops the pool's reference; any tiled resource still bound to this
            // chunk keeps it alive until unmapped/destroyed, otherwise MakePoolMem's deleter defers free.
            ts.poolChunks.pop_back();
        }
        r->b.store.bytes = (uint64_t)newTiles * EPI_VK_TILE_BYTES;
        r->width = (UINT)std::min<uint64_t>(r->b.store.bytes, 0xFFFFFFFFULL);
    }
}
