// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - in-process VkDeviceMemory sub-allocator.
// Pure C++ free-list/coalescing pool; tools/smmu_test/umd_vk_test.cxx exercises it on the host.
#pragma once

#include "epiumd_vk_util.h"

#include <algorithm>
#include <stddef.h>
#include <stdint.h>
#include <vector>

static const uint64_t EPI_VK_SUBALLOC_CHUNK_BYTES    = 16ULL << 20; // 16 MiB primary chunk size
static const uint64_t EPI_VK_SUBALLOC_FALLBACK_BYTES = 8ULL << 20;  // 8 MiB fallback chunk size
static const uint64_t EPI_VK_SUBALLOC_MAX_BYTES      = 4ULL << 20;  // <= 4 MiB sub-allocated; > 4 MiB dedicated
static const uint64_t EPI_VK_SUBALLOC_MIN_ALIGN      = 256ULL;
static const uint32_t EPI_VK_SUBALLOC_MAX_WARM       = 2u;          // empty chunks kept warm per pool
static const uint32_t EPI_VK_SUBALLOC_MAX_MEM_TYPES  = 32u;         // VK_MAX_MEMORY_TYPES
static const uint32_t EPI_VK_SUBALLOC_MAX_POOLS      = EPI_VK_SUBALLOC_MAX_MEM_TYPES * 2u;

// Separate pools for linear buffers vs optimal images guarantee bufferImageGranularity can never conflict.
enum class EpiVkMemClass : uint8_t {
    LinearBuffer = 0,
    OptimalImage = 1,
};

struct EpiVkSubAlloc {
    uint64_t memHandle = 0;   // VkDeviceMemory cast to uint64_t; 0 means empty/unallocated
    uint64_t offset = 0;      // byte offset within memHandle (0 for dedicated)
    uint64_t size = 0;        // allocated byte size
    uint8_t* map = nullptr;   // host-mapped pointer (chunk->map + offset), or nullptr if not mapped
    uint32_t poolIndex = 0;   // (memTypeIndex << 1) | (uint32_t)memClass
    uint32_t chunkId = 0;     // 0 == dedicated vkAllocateMemory, >0 == pooled chunk ID

    bool Valid() const { return memHandle != 0; }
    bool IsDedicated() const { return memHandle != 0 && chunkId == 0; }
};

struct EpiVkFreeRange {
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct EpiVkSubChunk {
    uint32_t id = 0;
    uint64_t memHandle = 0;
    uint64_t size = 0;
    uint64_t usedBytes = 0;
    uint32_t allocCount = 0;
    uint8_t* map = nullptr;
    std::vector<EpiVkFreeRange> freeList;   // sorted by offset, non-overlapping, always coalesced
};

struct EpiVkSubPool {
    uint32_t memTypeIndex = 0;
    EpiVkMemClass memClass = EpiVkMemClass::LinearBuffer;
    bool hostMap = false;
    std::vector<EpiVkSubChunk> chunks;
};

struct EpiVkSubAllocator {
    uint64_t chunkBytes = EPI_VK_SUBALLOC_CHUNK_BYTES;
    uint64_t fallbackChunkBytes = EPI_VK_SUBALLOC_FALLBACK_BYTES;
    uint64_t maxSubAllocBytes = EPI_VK_SUBALLOC_MAX_BYTES;
    uint32_t maxWarmChunks = EPI_VK_SUBALLOC_MAX_WARM;
    uint32_t nextChunkId = 1u;

    EpiVkSubPool pools[EPI_VK_SUBALLOC_MAX_POOLS];

    uint64_t statSubAllocs = 0;
    uint64_t statSubFrees = 0;
    uint64_t statDedicatedAllocs = 0;
    uint64_t statDedicatedFrees = 0;
    uint64_t statChunksCreated = 0;
    uint64_t statChunksFreed = 0;

    static inline uint32_t PoolIndex(uint32_t memTypeIndex, EpiVkMemClass memClass)
    {
        return (memTypeIndex << 1u) | (uint32_t)memClass;
    }

    static bool TryAllocFromChunk(EpiVkSubChunk& c, uint32_t poolIndex, uint64_t size, uint64_t align, EpiVkSubAlloc* out)
    {
        size_t bestIdx = c.freeList.size();
        uint64_t bestRangeSize = UINT64_MAX;
        uint64_t bestAlignedOff = 0;
        for (size_t i = 0; i < c.freeList.size(); ++i) {
            const EpiVkFreeRange& r = c.freeList[i];
            if (r.size < size) continue;
            const uint64_t aligned = EpiVkAlignUp(r.offset, align);
            if (aligned < r.offset) continue;
            const uint64_t end = r.offset + r.size;
            if (aligned > end || end - aligned < size) continue;
            if (r.size < bestRangeSize) {
                bestRangeSize = r.size;
                bestIdx = i;
                bestAlignedOff = aligned;
                if (r.size == size && aligned == r.offset) break;
            }
        }
        if (bestIdx == c.freeList.size()) return false;

        const EpiVkFreeRange orig = c.freeList[bestIdx];
        const uint64_t prefix = bestAlignedOff - orig.offset;
        const uint64_t suffixOff = bestAlignedOff + size;
        const uint64_t suffixSize = (orig.offset + orig.size) - suffixOff;
        if (prefix > 0 && suffixSize > 0) {
            c.freeList[bestIdx].size = prefix;
            c.freeList.insert(c.freeList.begin() + (ptrdiff_t)(bestIdx + 1u), { suffixOff, suffixSize });
        } else if (prefix > 0) {
            c.freeList[bestIdx].size = prefix;
        } else if (suffixSize > 0) {
            c.freeList[bestIdx].offset = suffixOff;
            c.freeList[bestIdx].size = suffixSize;
        } else {
            c.freeList.erase(c.freeList.begin() + (ptrdiff_t)bestIdx);
        }
        c.usedBytes += size;
        ++c.allocCount;

        out->memHandle = c.memHandle;
        out->offset = bestAlignedOff;
        out->size = size;
        out->map = c.map ? (c.map + bestAlignedOff) : nullptr;
        out->poolIndex = poolIndex;
        out->chunkId = c.id;
        return true;
    }

    template <typename Backend>
    EpiVkSubAlloc Alloc(Backend& backend, uint64_t size, uint64_t alignment, uint32_t memTypeIndex,
                        EpiVkMemClass memClass, bool hostMap, bool forceDedicated = false)
    {
        EpiVkSubAlloc res = {};
        if (size == 0) size = 1u;
        const uint64_t align = alignment > EPI_VK_SUBALLOC_MIN_ALIGN ? alignment : EPI_VK_SUBALLOC_MIN_ALIGN;
        const bool poolEligible = !forceDedicated && size <= maxSubAllocBytes && align <= maxSubAllocBytes &&
                                  memTypeIndex < EPI_VK_SUBALLOC_MAX_MEM_TYPES;

        if (poolEligible) {
            const uint32_t poolIdx = PoolIndex(memTypeIndex, memClass);
            EpiVkSubPool& pool = pools[poolIdx];
            if (pool.chunks.empty()) {
                pool.memTypeIndex = memTypeIndex;
                pool.memClass = memClass;
                pool.hostMap = hostMap;
            }
            if (pool.hostMap == hostMap) {
                // Prefer non-empty chunks first to pack live allocations tightly and keep warm chunks clean for eviction.
                for (EpiVkSubChunk& c : pool.chunks) {
                    if (c.allocCount > 0 && TryAllocFromChunk(c, poolIdx, size, align, &res)) {
                        ++statSubAllocs;
                        return res;
                    }
                }
                for (EpiVkSubChunk& c : pool.chunks) {
                    if (c.allocCount == 0 && TryAllocFromChunk(c, poolIdx, size, align, &res)) {
                        ++statSubAllocs;
                        return res;
                    }
                }

                // Allocate a new chunk (16 MiB primary, 8 MiB fallback on OOM).
                uint64_t mem = 0;
                uint8_t* map = nullptr;
                uint64_t gotBytes = 0;
                const uint64_t primarySize = std::max(chunkBytes, EpiVkAlignUp(size, align));
                if (backend.AllocMemory(memTypeIndex, primarySize, hostMap, &mem, &map) && mem != 0) {
                    gotBytes = primarySize;
                } else if (fallbackChunkBytes < primarySize && fallbackChunkBytes >= size && fallbackChunkBytes >= align &&
                           backend.AllocMemory(memTypeIndex, fallbackChunkBytes, hostMap, &mem, &map) && mem != 0) {
                    gotBytes = fallbackChunkBytes;
                }
                if (gotBytes > 0) {
                    EpiVkSubChunk c;
                    c.id = nextChunkId++;
                    if (c.id == 0) c.id = nextChunkId++;
                    c.memHandle = mem;
                    c.size = gotBytes;
                    c.map = map;
                    c.freeList.push_back({ 0, gotBytes });
                    pool.chunks.push_back(std::move(c));
                    ++statChunksCreated;
                    if (TryAllocFromChunk(pool.chunks.back(), poolIdx, size, align, &res)) {
                        ++statSubAllocs;
                        return res;
                    }
                }
            }
        }

        // Dedicated allocation path (> 4 MiB, forced dedicated, or chunk OOM fallback).
        uint64_t mem = 0;
        uint8_t* map = nullptr;
        if (!backend.AllocMemory(memTypeIndex, size, hostMap, &mem, &map) || mem == 0) return res;
        res.memHandle = mem;
        res.offset = 0;
        res.size = size;
        res.map = map;
        res.poolIndex = memTypeIndex < EPI_VK_SUBALLOC_MAX_MEM_TYPES ? PoolIndex(memTypeIndex, memClass) : 0u;
        res.chunkId = 0;
        ++statDedicatedAllocs;
        return res;
    }

    template <typename Backend>
    void Free(Backend& backend, const EpiVkSubAlloc& alloc)
    {
        if (!alloc.Valid()) return;
        if (alloc.IsDedicated()) {
            backend.FreeMemory(alloc.memHandle, alloc.map != nullptr);
            ++statDedicatedFrees;
            return;
        }
        if (alloc.poolIndex >= EPI_VK_SUBALLOC_MAX_POOLS) return;
        EpiVkSubPool& pool = pools[alloc.poolIndex];
        size_t chunkIdx = pool.chunks.size();
        for (size_t i = 0; i < pool.chunks.size(); ++i) {
            if (pool.chunks[i].id == alloc.chunkId) { chunkIdx = i; break; }
        }
        if (chunkIdx == pool.chunks.size()) return;

        EpiVkSubChunk& c = pool.chunks[chunkIdx];
        auto it = std::lower_bound(c.freeList.begin(), c.freeList.end(), alloc.offset,
                                   [](const EpiVkFreeRange& r, uint64_t off) { return r.offset < off; });
        const bool mergeLeft = (it != c.freeList.begin()) && ((it - 1)->offset + (it - 1)->size == alloc.offset);
        const bool mergeRight = (it != c.freeList.end()) && (alloc.offset + alloc.size == it->offset);
        if (mergeLeft && mergeRight) {
            (it - 1)->size += alloc.size + it->size;
            c.freeList.erase(it);
        } else if (mergeLeft) {
            (it - 1)->size += alloc.size;
        } else if (mergeRight) {
            it->offset = alloc.offset;
            it->size += alloc.size;
        } else {
            c.freeList.insert(it, { alloc.offset, alloc.size });
        }
        c.usedBytes -= alloc.size;
        --c.allocCount;
        ++statSubFrees;

        if (c.allocCount == 0) {
            uint32_t emptyCount = 0;
            for (const EpiVkSubChunk& ch : pool.chunks) {
                if (ch.allocCount == 0) ++emptyCount;
            }
            if (emptyCount > maxWarmChunks) {
                const uint64_t mem = c.memHandle;
                const bool mapped = c.map != nullptr;
                pool.chunks.erase(pool.chunks.begin() + (ptrdiff_t)chunkIdx);
                backend.FreeMemory(mem, mapped);
                ++statChunksFreed;
            }
        }
    }

    template <typename Backend>
    void Destroy(Backend& backend)
    {
        for (EpiVkSubPool& pool : pools) {
            for (EpiVkSubChunk& c : pool.chunks) {
                if (c.memHandle != 0) {
                    backend.FreeMemory(c.memHandle, c.map != nullptr);
                    ++statChunksFreed;
                }
            }
            pool.chunks.clear();
        }
    }

    uint32_t LiveChunkCount(uint32_t memTypeIndex, EpiVkMemClass memClass) const
    {
        if (memTypeIndex >= EPI_VK_SUBALLOC_MAX_MEM_TYPES) return 0u;
        return (uint32_t)pools[PoolIndex(memTypeIndex, memClass)].chunks.size();
    }

    uint32_t EmptyChunkCount(uint32_t memTypeIndex, EpiVkMemClass memClass) const
    {
        if (memTypeIndex >= EPI_VK_SUBALLOC_MAX_MEM_TYPES) return 0u;
        uint32_t n = 0;
        for (const EpiVkSubChunk& c : pools[PoolIndex(memTypeIndex, memClass)].chunks) {
            if (c.allocCount == 0) ++n;
        }
        return n;
    }

    uint64_t UsedBytes(uint32_t memTypeIndex, EpiVkMemClass memClass) const
    {
        if (memTypeIndex >= EPI_VK_SUBALLOC_MAX_MEM_TYPES) return 0u;
        uint64_t total = 0;
        for (const EpiVkSubChunk& c : pools[PoolIndex(memTypeIndex, memClass)].chunks) total += c.usedBytes;
        return total;
    }

    uint64_t TotalChunkBytes() const
    {
        uint64_t total = 0;
        for (const EpiVkSubPool& pool : pools) {
            for (const EpiVkSubChunk& c : pool.chunks) total += c.size;
        }
        return total;
    }
};
