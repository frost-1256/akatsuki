/*
 * Epinephrine WDDM 2.3 / D3DKMT kernel backend for Mesa Turnip (Adreno 642L / A6xx).
 * SPDX-License-Identifier: MIT
 *
 * Bridges Turnip's tu_knl interface directly to Akatsuki Epinephrine.sys via standard
 * Windows WDDM 2.0+ D3DKMT* thunks in gdi32.dll (W-5a protected PM4 IB1 submission,
 * Write-Combined VidMem BOs with per-process GpuMmu VAs, and WDDM monitored fences).
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "util/os_misc.h"
#include "util/timespec.h"
#include "util/u_debug.h"
#include "util/u_dynarray.h"
#include "vk_sync.h"
#include "vk_sync_timeline.h"
#include "vk_util.h"

#include "tu_cs.h"
#include "tu_device.h"
#include "tu_knl.h"
#include "tu_knl_epinephrine_zombie.h"
#include "tu_queue.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
typedef LONG NTSTATUS;
#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif
#ifndef STATUS_PENDING
#define STATUS_PENDING ((NTSTATUS)0x00000103L)
#endif
#ifndef STATUS_DEVICE_REMOVED
#define STATUS_DEVICE_REMOVED ((NTSTATUS)0xC00002B6L)
#endif
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3dkmthk.h>
#pragma warning(pop)

/* Must match src/epinephrine/epi_wddm.hxx */
#define EPI_UMD_ADAPTER_MAGIC 0x4D555045u /* 'EPUM' */
#define EPI_ALLOC_MAGIC       0x43415045u /* 'EPAC' */
#define EPI_ALLOC_CPUVIS      0x10u
#define EPI_ALLOC_APERTURE    0x40u
/* Must match src/epinephrine/epi_w5.hxx. The KMD drops larger IB1s but still
 * signals their fence, so they must never be submitted. It only sees the first
 * IB1 of a chain, and the CP takes the size of the others from the chain packet,
 * so all of them have to be checked here.
 */
#define EPI_W5_MAX_IB_BYTES   65536u

#define EPI_ESCAPE_MAGIC            0x43534550u /* 'PESC' */
#define EPI_ESCAPE_CONTEXT_STATUS   1u
#define EPI_ESCAPE_WARM_RESTART     2u
#define EPI_ESCAPE_PANEL_HBM        3u
#define EPI_ESCAPE_QUERY_GPU_INFO   4u
#define EPI_ESCAPE_GPU_INFO_VERSION 1u
#define EPI_ESCAPE_ADAPTER_NAME_LEN 64u
/* Must match src/epinephrine/epi_prr_probe.hxx & epi_soc_profile.hxx */
#define EPI_GPU_FEAT_SPARSE_PRR     (1u << 6)

/* EPI_ESCAPE in epi_wddm.hxx */
struct epi_escape {
   uint32_t magic;
   uint32_t op;
   uint32_t dropped;     /* IB1s that did not run although their fence signals */
   uint32_t last_status; /* NTSTATUS of the last one */
};

/* EPI_ESCAPE_GPU_INFO in epi_wddm.hxx (fixed 128-byte ABI v1) */
struct epi_escape_gpu_info {
   uint32_t magic;
   uint32_t op;
   uint32_t struct_version;
   uint32_t struct_bytes;
   uint32_t chip_id;
   uint32_t gpu_id;
   uint32_t gmem_size_bytes;
   uint32_t ccu_count;
   uint64_t gmem_base;
   uint32_t va_bits;
   uint32_t max_freq_hz;
   uint32_t features;
   uint32_t soc_id;
   uint32_t panel_id;
   uint32_t reserved;
   char     adapter_name[EPI_ESCAPE_ADAPTER_NAME_LEN];
};
static_assert(sizeof(struct epi_escape_gpu_info) == 128, "EPI_ESCAPE_GPU_INFO must be 128 bytes");
static_assert(offsetof(struct epi_escape_gpu_info, chip_id) == 0x10 &&
              offsetof(struct epi_escape_gpu_info, gmem_base) == 0x20 &&
              offsetof(struct epi_escape_gpu_info, va_bits) == 0x28 &&
              offsetof(struct epi_escape_gpu_info, adapter_name) == 0x40,
              "EPI_ESCAPE_GPU_INFO field offsets must match epi_wddm.hxx");

struct epi_adapter_private_info {
   uint32_t magic;
   uint32_t version;
   uint32_t wddm_version;
   uint32_t vidmem_bytes;
};

struct epi_alloc_desc {
   uint32_t magic;
   uint32_t flags;
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   D3DDDIFORMAT format;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID source_id;
   D3DDDI_RATIONAL refresh_rate;
   uint32_t size_bytes;
};
static_assert(sizeof(struct epi_alloc_desc) == 40, "EPI_ALLOC_DESC must be 40 bytes");

struct epi_physical_device {
   LUID adapter_luid;
   uint32_t vidmem_bytes;
   uint32_t wddm_version;
   uint32_t ccu_count;
   uint32_t va_bits;
   uint32_t max_freq_hz;
   uint32_t features;
   uint32_t soc_id;
   uint32_t panel_id;
   bool has_kmd_gpu_info;
};

#define EPI_ZOMBIE_MAX_COUNT 256u
#define EPI_ZOMBIE_MAX_BYTES (128ull << 20)

struct epi_device {
   D3DKMT_HANDLE hAdapter;
   D3DKMT_HANDLE hDevice;
   D3DKMT_HANDLE hPagingQueue;
   D3DKMT_HANDLE hPagingFence;
   volatile uint64_t *paging_fence_cpu;
   D3DKMT_HANDLE hContext;
   D3DKMT_HANDLE hRenderFence;
   volatile uint64_t *render_fence_cpu;
   uint64_t render_fence_val;
   int32_t gpu_fence_broken;
   int32_t zombie_count_hint;
   mtx_t submit_mutex;
   mtx_t zombie_mutex;
   struct epi_zombie_queue zombies;
};

struct epi_submit_entry {
   uint64_t gpuva;
   uint32_t size;
};

struct epi_bind_entry {
   uint64_t dst_va;
   D3DKMT_HANDLE hAllocation; /* 0 = unmap / map-zero */
   uint64_t bo_offset;
   uint64_t size;
   uint64_t alloc_size;
   bool mapped_zero;
};

struct epi_queue_submit {
   struct util_dynarray entries;
   struct util_dynarray binds;
   uint32_t max_ib_bytes; /* including the chained IB1s, which are not in entries */
};

struct vk_epi_syncobj {
   struct vk_sync vk;
   mtx_t lock;
   bool signaled;
   uint64_t fence_val;
};

static inline void
epi_memory_barrier(void)
{
   __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline uint64_t
epi_read_completed_fence(const struct epi_device *edev)
{
   if (!edev->render_fence_cpu)
      return 0;
   uint64_t v = *edev->render_fence_cpu;
   epi_memory_barrier();
   return v;
}

static void
epi_destroy_alloc_now(struct epi_device *edev, D3DKMT_HANDLE hAlloc, bool mapped)
{
   if (!edev || !hAlloc)
      return;
   if (mapped) {
      D3DKMT_UNLOCK2 ul = {};
      ul.hDevice = edev->hDevice;
      ul.hAllocation = hAlloc;
      D3DKMTUnlock2(&ul);
   }
   D3DKMT_EVICT ev = {};
   ev.hDevice = edev->hDevice;
   ev.NumAllocations = 1;
   ev.AllocationList = &hAlloc;
   D3DKMTEvict(&ev);

   D3DKMT_DESTROYALLOCATION2 da = {};
   da.hDevice = edev->hDevice;
   da.phAllocationList = &hAlloc;
   da.AllocationCount = 1;
   D3DKMTDestroyAllocation2(&da);
}

static bool
epi_has_zombies(struct epi_device *edev)
{
   if (!edev)
      return false;
   mtx_lock(&edev->zombie_mutex);
   bool has = edev->zombies.count > 0;
   mtx_unlock(&edev->zombie_mutex);
   return has;
}

static VkResult
epi_wait_fence_val(struct epi_device *edev, uint64_t val, uint64_t abs_timeout_ns);

/* Reaps deferred BOs whose GPU fence has completed. When wait_all is false,
 * this is non-blocking and lock-free whenever no zombies are pending.
 */
static void
epi_reap_zombies(struct epi_device *edev, bool wait_all)
{
   if (!edev || p_atomic_read(&edev->gpu_fence_broken) != 0)
      return;
   if (!wait_all && p_atomic_read(&edev->zombie_count_hint) == 0)
      return;

   if (wait_all) {
      mtx_lock(&edev->zombie_mutex);
      const struct epi_zombie_bo *tail = epi_zombie_queue_peek_tail(&edev->zombies);
      const uint64_t target = tail ? tail->fence : 0;
      mtx_unlock(&edev->zombie_mutex);
      if (target == 0)
         return;
      if (epi_wait_fence_val(edev, target, UINT64_MAX) != VK_SUCCESS)
         return;
   }

   struct epi_zombie_bo batch[32];
   for (;;) {
      const uint64_t completed = epi_read_completed_fence(edev);
      mtx_lock(&edev->zombie_mutex);
      size_t n = epi_zombie_queue_pop_completed(&edev->zombies, completed, batch, ARRAY_SIZE(batch));
      p_atomic_set(&edev->zombie_count_hint, (int32_t)edev->zombies.count);
      mtx_unlock(&edev->zombie_mutex);
      if (n == 0)
         break;
      for (size_t i = 0; i < n; ++i)
         epi_destroy_alloc_now(edev, (D3DKMT_HANDLE)batch[i].hAlloc, batch[i].mapped);
      if (n < ARRAY_SIZE(batch))
         break;
   }
}

static VkResult
epi_wait_fence_val(struct epi_device *edev, uint64_t val, uint64_t abs_timeout_ns)
{
   if (val == 0)
      return VK_SUCCESS;
   if (edev->render_fence_cpu && *edev->render_fence_cpu >= val) {
      epi_memory_barrier();
      return VK_SUCCESS;
   }

   /* Poll briefly before kernel wait if timeout is 0 */
   if (abs_timeout_ns == 0) {
      if (edev->render_fence_cpu && *edev->render_fence_cpu >= val) {
         epi_memory_barrier();
         return VK_SUCCESS;
      }
      return VK_TIMEOUT;
   }

   /* Finite deadline: use an async KEVENT so a GPU hang never blocks DWM indefinitely. */
   if (abs_timeout_ns != UINT64_MAX) {
      int64_t now = os_time_get_nano();
      if (now >= (int64_t)abs_timeout_ns) {
         if (edev->render_fence_cpu && *edev->render_fence_cpu >= val) {
            epi_memory_barrier();
            return VK_SUCCESS;
         }
         return VK_TIMEOUT;
      }
      uint64_t rem_ms = ((uint64_t)((int64_t)abs_timeout_ns - now) + 999999ULL) / 1000000ULL;
      if (rem_ms > 0xFFFFFFFEULL)
         rem_ms = 0xFFFFFFFEULL;

      HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
      if (ev != NULL) {
         D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
         w.hDevice = edev->hDevice;
         w.ObjectCount = 1;
         w.ObjectHandleArray = &edev->hRenderFence;
         w.FenceValueArray = &val;
         w.hAsyncEvent = ev;
         NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&w);
         if (!NT_SUCCESS(st)) {
            CloseHandle(ev);
            return VK_ERROR_DEVICE_LOST;
         }
         DWORD wr = WaitForSingleObject(ev, (DWORD)rem_ms);
         CloseHandle(ev);
         epi_memory_barrier();
         if (wr == WAIT_OBJECT_0 || (edev->render_fence_cpu && *edev->render_fence_cpu >= val))
            return VK_SUCCESS;
         if (wr == WAIT_TIMEOUT)
            return VK_TIMEOUT;
         return VK_ERROR_DEVICE_LOST;
      }
   }

   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
   w.hDevice = edev->hDevice;
   w.ObjectCount = 1;
   w.ObjectHandleArray = &edev->hRenderFence;
   w.FenceValueArray = &val;
   NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&w);
   epi_memory_barrier();
   if (!NT_SUCCESS(st))
      return VK_ERROR_DEVICE_LOST;
   return VK_SUCCESS;
}

static NTSTATUS
epi_wait_paging_fence(struct epi_device *edev, uint64_t val)
{
   if (val == 0)
      return 0;
   if (edev->paging_fence_cpu && *edev->paging_fence_cpu >= val) {
      epi_memory_barrier();
      return 0;
   }
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
   w.hDevice = edev->hDevice;
   w.ObjectCount = 1;
   w.ObjectHandleArray = &edev->hPagingFence;
   w.FenceValueArray = &val;
   NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&w);
   epi_memory_barrier();
   return st;
}

/* Caller must hold edev->submit_mutex.
 * D3DKMTUpdateGpuVirtualAddress waits until hRenderFence >= FenceValue, applies
 * the page table updates + TLB flush on VidMm's paging engine, and signals
 * hRenderFence = FenceValue + 1 upon completion.
 */
static NTSTATUS
epi_update_gpu_va(struct epi_device *edev,
                  D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *ops,
                  uint32_t op_count,
                  uint64_t *out_fence)
{
   const uint64_t wait_fence = edev->render_fence_val;
   D3DKMT_UPDATEGPUVIRTUALADDRESS u = {};
   u.hDevice = edev->hDevice;
   u.hContext = edev->hContext;
   u.hFenceObject = edev->hRenderFence;
   u.NumOperations = op_count;
   u.Operations = ops;
   u.FenceValue = wait_fence;
   u.Flags.DoNotWait = 0;

   NTSTATUS st = D3DKMTUpdateGpuVirtualAddress(&u);
   if (NT_SUCCESS(st)) {
      edev->render_fence_val = wait_fence + 1;
      *out_fence = edev->render_fence_val;
   }
   return st;
}

/* ---- vk_sync implementation backed by WDDM monitored fences ---- */

static VkResult
vk_epi_sync_init(struct vk_device *vk_dev, struct vk_sync *sync, uint64_t initial_value)
{
   struct vk_epi_syncobj *s = container_of(sync, struct vk_epi_syncobj, vk);
   mtx_init(&s->lock, mtx_plain);
   s->signaled = initial_value != 0;
   s->fence_val = 0;
   return VK_SUCCESS;
}

static void
vk_epi_sync_finish(struct vk_device *vk_dev, struct vk_sync *sync)
{
   struct vk_epi_syncobj *s = container_of(sync, struct vk_epi_syncobj, vk);
   mtx_destroy(&s->lock);
}

static VkResult
vk_epi_sync_signal(struct vk_device *vk_dev, struct vk_sync *sync, uint64_t value)
{
   struct vk_epi_syncobj *s = container_of(sync, struct vk_epi_syncobj, vk);
   mtx_lock(&s->lock);
   s->signaled = true;
   s->fence_val = 0;
   mtx_unlock(&s->lock);
   return VK_SUCCESS;
}

static VkResult
vk_epi_sync_reset(struct vk_device *vk_dev, struct vk_sync *sync)
{
   struct vk_epi_syncobj *s = container_of(sync, struct vk_epi_syncobj, vk);
   mtx_lock(&s->lock);
   s->signaled = false;
   s->fence_val = 0;
   mtx_unlock(&s->lock);
   return VK_SUCCESS;
}

static VkResult
vk_epi_sync_move(struct vk_device *vk_dev, struct vk_sync *dst, struct vk_sync *src)
{
   struct vk_epi_syncobj *d = container_of(dst, struct vk_epi_syncobj, vk);
   struct vk_epi_syncobj *s = container_of(src, struct vk_epi_syncobj, vk);
   mtx_lock(&s->lock);
   bool sig = s->signaled;
   uint64_t fv = s->fence_val;
   s->signaled = false;
   s->fence_val = 0;
   mtx_unlock(&s->lock);

   mtx_lock(&d->lock);
   d->signaled = sig;
   d->fence_val = fv;
   mtx_unlock(&d->lock);
   return VK_SUCCESS;
}

static VkResult
vk_epi_sync_wait_many(struct vk_device *vk_dev,
                      uint32_t wait_count,
                      const struct vk_sync_wait *waits,
                      enum vk_sync_wait_flags wait_flags,
                      uint64_t abs_timeout_ns)
{
   struct tu_device *dev = container_of(vk_dev, struct tu_device, vk);
   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return VK_ERROR_DEVICE_LOST;

   const bool wait_any = (wait_flags & VK_SYNC_WAIT_ANY) != 0;
   const bool wait_pending = (wait_flags & VK_SYNC_WAIT_PENDING) != 0;
   uint64_t max_fence = 0;

   for (uint32_t i = 0; i < wait_count; ++i) {
      struct vk_epi_syncobj *s = container_of(waits[i].sync, struct vk_epi_syncobj, vk);
      mtx_lock(&s->lock);
      bool sig = s->signaled;
      uint64_t fv = s->fence_val;
      mtx_unlock(&s->lock);

      if (!sig && fv == 0) {
         if (wait_any)
            continue;
         return VK_TIMEOUT;
      }
      if (wait_pending) {
         if (wait_any)
            return VK_SUCCESS;
         continue;
      }
      if (wait_any) {
         if (fv == 0)
            return VK_SUCCESS;
         VkResult r = epi_wait_fence_val(edev, fv, abs_timeout_ns);
         if (r == VK_SUCCESS)
            return VK_SUCCESS;
         continue;
      }
      if (fv > max_fence)
         max_fence = fv;
   }

   if (wait_pending)
      return VK_SUCCESS;

   if (wait_any)
      return wait_count == 0 ? VK_SUCCESS : VK_TIMEOUT;

   if (max_fence > 0)
      return epi_wait_fence_val(edev, max_fence, abs_timeout_ns);
   return VK_SUCCESS;
}

static const struct vk_sync_type vk_epi_sync_type = {
   .size = sizeof(struct vk_epi_syncobj),
   .features = static_cast<enum vk_sync_features>(
      VK_SYNC_FEATURE_BINARY |
      VK_SYNC_FEATURE_GPU_WAIT |
      VK_SYNC_FEATURE_GPU_MULTI_WAIT |
      VK_SYNC_FEATURE_CPU_WAIT |
      VK_SYNC_FEATURE_CPU_RESET |
      VK_SYNC_FEATURE_CPU_SIGNAL |
      VK_SYNC_FEATURE_WAIT_ANY |
      VK_SYNC_FEATURE_WAIT_PENDING),
   .init = vk_epi_sync_init,
   .finish = vk_epi_sync_finish,
   .signal = vk_epi_sync_signal,
   .reset = vk_epi_sync_reset,
   .move = vk_epi_sync_move,
   .wait_many = vk_epi_sync_wait_many,
};

/* ---- tu_knl callbacks ---- */

static VkResult
epi_device_init(struct tu_device *dev)
{
   struct epi_physical_device *epdev =
      static_cast<struct epi_physical_device *>(dev->physical_device->epi_pdev);
   if (!epdev)
      return vk_error(dev, VK_ERROR_INITIALIZATION_FAILED);

   struct epi_device *edev = static_cast<struct epi_device *>(
      vk_zalloc(&dev->vk.alloc, sizeof(*edev), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE));
   if (!edev)
      return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   mtx_init(&edev->submit_mutex, mtx_plain);
   mtx_init(&edev->zombie_mutex, mtx_plain);
   epi_zombie_queue_init(&edev->zombies);

   D3DKMT_OPENADAPTERFROMLUID oa = {};
   oa.AdapterLuid = epdev->adapter_luid;
   NTSTATUS st = D3DKMTOpenAdapterFromLuid(&oa);
   if (!NT_SUCCESS(st)) {
      mesa_loge("epinephrine: D3DKMTOpenAdapterFromLuid failed (0x%08x)", (unsigned)st);
      goto fail;
   }
   edev->hAdapter = oa.hAdapter;

   {
      D3DKMT_CREATEDEVICE cd = {};
      cd.hAdapter = edev->hAdapter;
      st = D3DKMTCreateDevice(&cd);
      if (!NT_SUCCESS(st)) {
         mesa_loge("epinephrine: D3DKMTCreateDevice failed (0x%08x)", (unsigned)st);
         goto fail;
      }
      edev->hDevice = cd.hDevice;
   }

   {
      D3DKMT_CREATEPAGINGQUEUE pq = {};
      pq.hDevice = edev->hDevice;
      pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
      st = D3DKMTCreatePagingQueue(&pq);
      if (!NT_SUCCESS(st)) {
         mesa_loge("epinephrine: D3DKMTCreatePagingQueue failed (0x%08x)", (unsigned)st);
         goto fail;
      }
      edev->hPagingQueue = pq.hPagingQueue;
      edev->hPagingFence = pq.hSyncObject;
      edev->paging_fence_cpu = static_cast<volatile uint64_t *>(pq.FenceValueCPUVirtualAddress);
   }

   {
      D3DKMT_CREATECONTEXTVIRTUAL cc = {};
      cc.hDevice = edev->hDevice;
      cc.NodeOrdinal = 0;
      cc.EngineAffinity = 1;
      st = D3DKMTCreateContextVirtual(&cc);
      if (!NT_SUCCESS(st)) {
         mesa_loge("epinephrine: D3DKMTCreateContextVirtual failed (0x%08x)", (unsigned)st);
         goto fail;
      }
      edev->hContext = cc.hContext;
   }

   {
      D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cso = {};
      cso.hDevice = edev->hDevice;
      cso.Info.Type = D3DDDI_MONITORED_FENCE;
      cso.Info.MonitoredFence.InitialFenceValue = 0;
      st = D3DKMTCreateSynchronizationObject2(&cso);
      if (!NT_SUCCESS(st)) {
         mesa_loge("epinephrine: D3DKMTCreateSynchronizationObject2 failed (0x%08x)", (unsigned)st);
         goto fail;
      }
      edev->hRenderFence = cso.hSyncObject;
      edev->render_fence_cpu =
         static_cast<volatile uint64_t *>(cso.Info.MonitoredFence.FenceValueCPUVirtualAddress);
      edev->render_fence_val = 0;
   }

   dev->epi_dev = edev;
   dev->fd = -1;
   return VK_SUCCESS;

fail:
   if (edev->hRenderFence) {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds = { edev->hRenderFence };
      D3DKMTDestroySynchronizationObject(&ds);
   }
   if (edev->hContext) {
      D3DKMT_DESTROYCONTEXT dc = { edev->hContext };
      D3DKMTDestroyContext(&dc);
   }
   if (edev->hPagingQueue) {
      D3DDDI_DESTROYPAGINGQUEUE dp = { edev->hPagingQueue };
      D3DKMTDestroyPagingQueue(&dp);
   }
   if (edev->hDevice) {
      D3DKMT_DESTROYDEVICE dd = { edev->hDevice };
      D3DKMTDestroyDevice(&dd);
   }
   if (edev->hAdapter) {
      D3DKMT_CLOSEADAPTER ca = { edev->hAdapter };
      D3DKMTCloseAdapter(&ca);
   }
   epi_zombie_queue_fini(&edev->zombies);
   mtx_destroy(&edev->zombie_mutex);
   mtx_destroy(&edev->submit_mutex);
   vk_free(&dev->vk.alloc, edev);
   return vk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
}

static void
epi_device_finish(struct tu_device *dev)
{
   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return;

   mtx_lock(&edev->submit_mutex);
   const uint64_t final_fence = edev->render_fence_val;
   const bool fence_broken = (p_atomic_read(&edev->gpu_fence_broken) != 0);
   mtx_unlock(&edev->submit_mutex);

   bool gpu_idle = !fence_broken;
   if (gpu_idle && final_fence > 0) {
      if (epi_wait_fence_val(edev, final_fence, UINT64_MAX) != VK_SUCCESS)
         gpu_idle = false;
   }

   if (gpu_idle) {
      struct epi_zombie_bo batch[32];
      for (;;) {
         mtx_lock(&edev->zombie_mutex);
         size_t n = epi_zombie_queue_pop_all(&edev->zombies, batch, ARRAY_SIZE(batch));
         p_atomic_set(&edev->zombie_count_hint, (int32_t)edev->zombies.count);
         mtx_unlock(&edev->zombie_mutex);
         if (n == 0)
            break;
         for (size_t i = 0; i < n; ++i)
            epi_destroy_alloc_now(edev, (D3DKMT_HANDLE)batch[i].hAlloc, batch[i].mapped);
      }
   }
   epi_zombie_queue_fini(&edev->zombies);

   if (edev->hRenderFence) {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds = { edev->hRenderFence };
      D3DKMTDestroySynchronizationObject(&ds);
   }
   if (edev->hContext) {
      D3DKMT_DESTROYCONTEXT dc = { edev->hContext };
      D3DKMTDestroyContext(&dc);
   }
   if (edev->hPagingQueue) {
      D3DDDI_DESTROYPAGINGQUEUE dp = { edev->hPagingQueue };
      D3DKMTDestroyPagingQueue(&dp);
   }
   if (edev->hDevice) {
      D3DKMT_DESTROYDEVICE dd = { edev->hDevice };
      D3DKMTDestroyDevice(&dd);
   }
   if (edev->hAdapter) {
      D3DKMT_CLOSEADAPTER ca = { edev->hAdapter };
      D3DKMTCloseAdapter(&ca);
   }
   mtx_destroy(&edev->zombie_mutex);
   mtx_destroy(&edev->submit_mutex);
   vk_free(&dev->vk.alloc, edev);
   dev->epi_dev = NULL;
}

static int
epi_device_get_gpu_timestamp(struct tu_device *dev, uint64_t *ts)
{
   LARGE_INTEGER qpc = {}, freq = {};
   QueryPerformanceCounter(&qpc);
   QueryPerformanceFrequency(&freq);
   if (freq.QuadPart > 0)
      *ts = (uint64_t)((double)qpc.QuadPart * (19200000.0 / (double)freq.QuadPart));
   else
      *ts = (uint64_t)qpc.QuadPart;
   return 0;
}

static int
epi_device_get_suspend_count(struct tu_device *dev, uint64_t *suspend_count)
{
   *suspend_count = 0;
   return 0;
}

/* The KMD completes the fence of an IB1 that it could not run, or that failed on
 * the GPU, because it cannot recover from a GPU timeout before the next boot. The
 * runtime calls this after every fence wait, so ask the KMD whether everything
 * that the context submitted has run.
 */
static VkResult
epi_device_check_status(struct tu_device *dev)
{
   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return VK_SUCCESS;

   struct epi_escape status = {};
   status.magic = EPI_ESCAPE_MAGIC;
   status.op = EPI_ESCAPE_CONTEXT_STATUS;

   D3DKMT_ESCAPE esc = {};
   esc.hAdapter = edev->hAdapter;
   esc.hDevice = edev->hDevice;
   esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   esc.pPrivateDriverData = &status;
   esc.PrivateDriverDataSize = sizeof(status);
   esc.hContext = edev->hContext;
   NTSTATUS st = D3DKMTEscape(&esc);
   if (st == STATUS_DEVICE_REMOVED)
      return vk_device_set_lost(&dev->vk, "the KMD device was removed");
   if (!NT_SUCCESS(st))
      return VK_SUCCESS; /* KMD before v20.0.2.175 */
   if (status.dropped)
      return vk_device_set_lost(&dev->vk, "the KMD dropped %u IB1s, the last one with 0x%08x",
                                status.dropped, status.last_status);
   return VK_SUCCESS;
}

static int
epi_submitqueue_new(struct tu_device *dev, struct tu_queue *queue)
{
   queue->msm_queue_id = 1;
   return 0;
}

static void
epi_submitqueue_close(struct tu_device *dev, struct tu_queue *queue)
{
   (void)dev;
   (void)queue;
}

static VkResult
epi_bo_init(struct tu_device *dev, struct vk_object_base *base,
            struct tu_bo **out_bo, uint64_t size, uint64_t align,
            uint64_t client_iova,
            VkMemoryPropertyFlags mem_property,
            enum tu_bo_alloc_flags flags,
            struct tu_sparse_vma *lazy_vma,
            const char *name)
{
   (void)align;
   (void)mem_property;
   (void)lazy_vma;

   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return vk_error(dev, VK_ERROR_DEVICE_LOST);

   uint64_t alloc_size = align64(size ? size : 4096ull, 4096ull);
   if (alloc_size > 0x7FFFFFFFull)
      return vk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   struct tu_bo *bo = static_cast<struct tu_bo *>(
      vk_zalloc(&dev->vk.alloc, sizeof(*bo), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE));
   if (!bo)
      return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   epi_reap_zombies(edev, false);

   struct epi_alloc_desc desc = {};
   desc.magic = EPI_ALLOC_MAGIC;
   /* Uncached aperture-only memory, so the 128 MB contiguous VidMem stays free for scanout primaries. */
   desc.flags = EPI_ALLOC_CPUVIS | EPI_ALLOC_APERTURE;
   desc.width = 1024;
   desc.height = (uint32_t)(alloc_size / 4096ull);
   desc.pitch = 4096;
   desc.format = D3DDDIFMT_A8R8G8B8;
   desc.size_bytes = (uint32_t)alloc_size;

   D3DKMT_HANDLE hAlloc = 0;
   D3DGPU_VIRTUAL_ADDRESS mapped_va = 0;
   VkResult fail_res = VK_ERROR_OUT_OF_DEVICE_MEMORY;

   for (int attempt = 0; attempt < 2; ++attempt) {
      D3DDDI_ALLOCATIONINFO2 ai = {};
      ai.pPrivateDriverData = &desc;
      ai.PrivateDriverDataSize = sizeof(desc);

      D3DKMT_CREATEALLOCATION ca = {};
      ca.hDevice = edev->hDevice;
      ca.NumAllocations = 1;
      ca.pAllocationInfo2 = &ai;
      NTSTATUS st = D3DKMTCreateAllocation2(&ca);
      if (!NT_SUCCESS(st)) {
         if (attempt == 0 && epi_has_zombies(edev)) {
            epi_reap_zombies(edev, true);
            continue;
         }
         mesa_loge("epinephrine: CreateAllocation2(%llu, %s) failed 0x%08x",
                   (unsigned long long)alloc_size, name ? name : "", (unsigned)st);
         fail_res = VK_ERROR_OUT_OF_DEVICE_MEMORY;
         break;
      }

      hAlloc = ai.hAllocation;

      D3DDDI_MAKERESIDENT mr = {};
      mr.hPagingQueue = edev->hPagingQueue;
      mr.NumAllocations = 1;
      mr.AllocationList = &hAlloc;
      mr.Flags.MustSucceed = 1;
      st = D3DKMTMakeResident(&mr);
      if (st == STATUS_PENDING || (NT_SUCCESS(st) && mr.PagingFenceValue > 0))
         st = epi_wait_paging_fence(edev, mr.PagingFenceValue);
      if (!NT_SUCCESS(st)) {
         D3DKMT_DESTROYALLOCATION2 da = {};
         da.hDevice = edev->hDevice;
         da.phAllocationList = &hAlloc;
         da.AllocationCount = 1;
         D3DKMTDestroyAllocation2(&da);
         hAlloc = 0;
         if (attempt == 0 && epi_has_zombies(edev)) {
            epi_reap_zombies(edev, true);
            continue;
         }
         mesa_loge("epinephrine: MakeResident(%s) failed 0x%08x", name ? name : "", (unsigned)st);
         fail_res = VK_ERROR_OUT_OF_DEVICE_MEMORY;
         break;
      }

      D3DDDI_MAPGPUVIRTUALADDRESS m = {};
      m.hPagingQueue = edev->hPagingQueue;
      m.hAllocation = hAlloc;
      m.BaseAddress = client_iova;
      if (client_iova == 0 && (flags & TU_BO_ALLOC_REPLAYABLE)) {
         m.MinimumAddress = 0x100000000ull;
         m.MaximumAddress = (1ull << 36) - 65536ull;
      }
      m.SizeInPages = alloc_size / 4096ull;
      m.Protection.Write = (flags & TU_BO_ALLOC_GPU_READ_ONLY) ? 0u : 1u;
      st = D3DKMTMapGpuVirtualAddress(&m);
      if (st == STATUS_PENDING || (NT_SUCCESS(st) && m.PagingFenceValue > 0))
         st = epi_wait_paging_fence(edev, m.PagingFenceValue);
      if (!NT_SUCCESS(st) || m.VirtualAddress == 0) {
         epi_destroy_alloc_now(edev, hAlloc, false);
         hAlloc = 0;
         if (attempt == 0 && epi_has_zombies(edev)) {
            epi_reap_zombies(edev, true);
            continue;
         }
         mesa_loge("epinephrine: MapGpuVirtualAddress(%s, base=0x%llx) failed 0x%08x",
                   name ? name : "", (unsigned long long)client_iova, (unsigned)st);
         fail_res = client_iova ? VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS
                                : VK_ERROR_OUT_OF_DEVICE_MEMORY;
         break;
      }

      mapped_va = m.VirtualAddress;
      break;
   }

   if (!hAlloc || !mapped_va) {
      vk_free(&dev->vk.alloc, bo);
      return vk_error(dev, fail_res);
   }

   bo->gem_handle = hAlloc;
   bo->size = alloc_size;
   bo->iova = mapped_va;
   bo->map = NULL;
   bo->name = name;
   bo->refcnt = 1;
   bo->never_unmap = true;
   bo->base = base;
   bo->unique_id = hAlloc;

   *out_bo = bo;
   return VK_SUCCESS;
}

VkResult
tu_epi_bo_init_import_gpuva(struct tu_device *dev,
                            struct vk_object_base *base,
                            struct tu_bo **out_bo,
                            uint64_t gpu_va,
                            uint64_t size_bytes,
                            void *cpu_ptr)
{
   if (!gpu_va || !size_bytes)
      return vk_error(dev, VK_ERROR_INVALID_EXTERNAL_HANDLE);

   struct tu_bo *bo = static_cast<struct tu_bo *>(
      vk_zalloc(&dev->vk.alloc, sizeof(*bo), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE));
   if (!bo)
      return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* External allocation owned by epiumd_vk's WDDM device in the same process GpuMmu space.
    * gem_handle=0 ensures epi_bo_finish does not unlock/evict/destroy the caller's handle. */
   bo->gem_handle = 0;
   bo->size = (size_bytes + 4095ull) & ~4095ull;
   bo->iova = gpu_va;
   bo->map = cpu_ptr;
   bo->name = "epi_ext_gpuva";
   bo->refcnt = 1;
   bo->never_unmap = true;
   bo->base = base;
   bo->unique_id = (uint32_t)((gpu_va >> 12) ^ (gpu_va >> 32));

   *out_bo = bo;
   return VK_SUCCESS;
}

static VkResult
epi_bo_init_dmabuf(struct tu_device *dev, struct tu_bo **out_bo,
                   uint64_t size, uint64_t align,
                   enum tu_bo_alloc_flags flags, int prime_fd)
{
   (void)out_bo; (void)size; (void)align; (void)flags; (void)prime_fd;
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static int
epi_bo_export_dmabuf(struct tu_device *dev, struct tu_bo *bo)
{
   (void)dev; (void)bo;
   return -1;
}

static VkResult
epi_bo_map(struct tu_device *dev, struct tu_bo *bo, void *placed_addr)
{
   (void)placed_addr;
   if (bo->map)
      return VK_SUCCESS;
   if (!bo->gem_handle)
      return vk_error(dev, VK_ERROR_MEMORY_MAP_FAILED);

   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return vk_error(dev, VK_ERROR_DEVICE_LOST);

   D3DKMT_LOCK2 lk = {};
   lk.hDevice = edev->hDevice;
   lk.hAllocation = bo->gem_handle;
   NTSTATUS st = D3DKMTLock2(&lk);
   if (!NT_SUCCESS(st) || !lk.pData) {
      mesa_loge("epinephrine: D3DKMTLock2(0x%x) failed 0x%08x", bo->gem_handle, (unsigned)st);
      return vk_error(dev, VK_ERROR_MEMORY_MAP_FAILED);
   }
   bo->map = lk.pData;
   return VK_SUCCESS;
}

static void
epi_bo_allow_dump(struct tu_device *dev, struct tu_bo *bo)
{
   (void)dev; (void)bo;
}

static void
epi_bo_finish(struct tu_device *dev, struct tu_bo *bo)
{
   if (!bo)
      return;
   if (!p_atomic_dec_zero(&bo->refcnt))
      return;

   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   const D3DKMT_HANDLE hAlloc = bo->gem_handle;
   const uint64_t bo_size = bo->size;
   const bool mapped = (bo->map != NULL);
   vk_free(&dev->vk.alloc, bo);

   if (!edev || !hAlloc)
      return;

   /* D3DKMTSubmitCommand has no allocation list under WDDM 2.3 GpuMmu, so VidMm
    * unmaps Level-3 PTEs immediately on Evict/DestroyAllocation2. Snapshot the
    * latest submitted fence under submit_mutex and defer teardown until the GPU
    * completes it, preventing premature SMMU translation faults with zero stall.
    */
   mtx_lock(&edev->submit_mutex);
   const uint64_t pending_fence = edev->render_fence_val;
   const bool fence_broken = (p_atomic_read(&edev->gpu_fence_broken) != 0);
   mtx_unlock(&edev->submit_mutex);

   if (fence_broken)
      return;

   const uint64_t completed = epi_read_completed_fence(edev);
   if (pending_fence == 0 || completed >= pending_fence) {
      epi_destroy_alloc_now(edev, hAlloc, mapped);
      epi_reap_zombies(edev, false);
      return;
   }

   struct epi_zombie_bo ready[32];
   size_t ready_n = 0;
   bool pushed = false;
   uint64_t pressure_fence = 0;

   mtx_lock(&edev->zombie_mutex);
   ready_n = epi_zombie_queue_pop_completed(&edev->zombies, completed, ready, ARRAY_SIZE(ready));
   pushed = epi_zombie_queue_push(&edev->zombies, (uint32_t)hAlloc, pending_fence, bo_size, mapped);
   p_atomic_set(&edev->zombie_count_hint, (int32_t)edev->zombies.count);
   if (pushed)
      (void)epi_zombie_queue_needs_pressure_wait(&edev->zombies,
                                                 EPI_ZOMBIE_MAX_COUNT,
                                                 EPI_ZOMBIE_MAX_BYTES,
                                                 &pressure_fence);
   mtx_unlock(&edev->zombie_mutex);

   for (size_t i = 0; i < ready_n; ++i)
      epi_destroy_alloc_now(edev, (D3DKMT_HANDLE)ready[i].hAlloc, ready[i].mapped);

   if (!pushed) {
      if (epi_wait_fence_val(edev, pending_fence, UINT64_MAX) == VK_SUCCESS)
         epi_destroy_alloc_now(edev, hAlloc, mapped);
      return;
   }

   if (pressure_fence > 0) {
      if (epi_wait_fence_val(edev, pressure_fence, UINT64_MAX) == VK_SUCCESS)
         epi_reap_zombies(edev, false);
   }
}

static void *
epi_submit_create(struct tu_device *device)
{
   struct epi_queue_submit *sub = static_cast<struct epi_queue_submit *>(
      vk_zalloc(&device->vk.alloc, sizeof(*sub), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE));
   if (sub) {
      util_dynarray_init(&sub->entries, NULL);
      util_dynarray_init(&sub->binds, NULL);
   }
   return sub;
}

static void
epi_submit_finish(struct tu_device *device, void *_submit)
{
   struct epi_queue_submit *sub = static_cast<struct epi_queue_submit *>(_submit);
   if (!sub)
      return;
   util_dynarray_fini(&sub->entries);
   util_dynarray_fini(&sub->binds);
   vk_free(&device->vk.alloc, sub);
}

static void
epi_submit_add_entries(struct tu_device *device, void *_submit,
                       struct tu_cs_entry *entries, unsigned num_entries)
{
   (void)device;
   struct epi_queue_submit *sub = static_cast<struct epi_queue_submit *>(_submit);
   const uint32_t chain_bytes = TU_CS_IB1_CHAIN_DWORDS * sizeof(uint32_t);
   uint32_t *tail = NULL; /* chain packet of the previous entry */

   /* Every D3DKMTSubmitCommand is scheduled on its own, so an IB1 of another
    * process can run in between and clobber the register state that a command
    * buffer carries from one entry to the next. Chain the entries of a command
    * buffer, so that the KMD sees only one IB1. Resubmitting a command buffer
    * writes the same chain packets again.
    */
   for (unsigned i = 0, next; i < num_entries; i = next) {
      const struct tu_cs_entry *entry = &entries[i];
      next = i + 1;
      if (!entry->bo || entry->size == 0)
         continue;
      while (next < num_entries && (!entries[next].bo || entries[next].size == 0))
         ++next;

      const bool chain = entry->chain && entry->bo->map && next < num_entries;
      const uint64_t gpuva = entry->bo->iova + entry->offset;
      const uint32_t size = entry->size + (chain ? chain_bytes : 0);

      sub->max_ib_bytes = MAX2(sub->max_ib_bytes, size);
      if (tail) {
         tail[0] = pm4_pkt7_hdr(CP_INDIRECT_BUFFER_CHAIN, 3);
         tail[1] = (uint32_t)gpuva;
         tail[2] = (uint32_t)(gpuva >> 32);
         tail[3] = size / sizeof(uint32_t);
      } else {
         struct epi_submit_entry e = {
            .gpuva = gpuva,
            .size = size,
         };
         util_dynarray_append(&sub->entries, e);
      }

      tail = chain ? (uint32_t *)((char *)entry->bo->map + entry->offset + entry->size) : NULL;
   }
}

static void
epi_submit_add_bind(struct tu_device *device, void *_submit,
                    struct tu_sparse_vma *vma, uint64_t vma_offset,
                    struct tu_bo *bo, uint64_t bo_offset, uint64_t size)
{
   (void)device;
   struct epi_queue_submit *sub = static_cast<struct epi_queue_submit *>(_submit);
   if (!sub || !vma || !vma->epi.iova || size == 0 || vma_offset >= vma->epi.size)
      return;

   uint64_t map_size = align64(size, 4096ull);
   if (map_size > vma->epi.size - vma_offset)
      map_size = vma->epi.size - vma_offset;
   if (map_size == 0)
      return;

   struct epi_bind_entry b = {};
   b.dst_va = vma->epi.iova + vma_offset;
   b.size = map_size;
   b.mapped_zero = vma->epi.mapped_zero;
   if (bo && bo->gem_handle != 0 && bo_offset < bo->size) {
      b.hAllocation = bo->gem_handle;
      b.bo_offset = bo_offset;
      b.alloc_size = MIN2(map_size, bo->size - bo_offset);
   }
   util_dynarray_append(&sub->binds, b);
}

static VkResult
epi_queue_submit(struct tu_queue *queue, void *_submit,
                 struct vk_sync_wait *waits, uint32_t wait_count,
                 struct vk_sync_signal *signals, uint32_t signal_count,
                 struct tu_u_trace_submission_data *u_trace_submission_data)
{
   (void)u_trace_submission_data;
   struct tu_device *dev = queue->device;
   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   struct epi_queue_submit *sub = static_cast<struct epi_queue_submit *>(_submit);
   if (!edev)
      return vk_error(dev, VK_ERROR_DEVICE_LOST);

   if (sub->max_ib_bytes > EPI_W5_MAX_IB_BYTES)
      return vk_device_set_lost(&dev->vk, "IB1 of %u bytes exceeds the KMD limit", sub->max_ib_bytes);

   if (wait_count > 0) {
      VkResult wr = vk_epi_sync_wait_many(&dev->vk, wait_count, waits, VK_SYNC_WAIT_COMPLETE, UINT64_MAX);
      if (wr != VK_SUCCESS)
         return wr;
   }

   mtx_lock(&edev->submit_mutex);
   epi_memory_barrier();

   const unsigned bind_count = util_dynarray_num_elements(&sub->binds, struct epi_bind_entry);
   const unsigned count = util_dynarray_num_elements(&sub->entries, struct epi_submit_entry);
   uint64_t fence_val = 0;

   if (bind_count > 0) {
      D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION stack_ops[32];
      D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *ops = stack_ops;
      if (bind_count > ARRAY_SIZE(stack_ops)) {
         ops = static_cast<D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *>(
            vk_zalloc(&dev->vk.alloc, sizeof(*ops) * bind_count, 8,
                      VK_SYSTEM_ALLOCATION_SCOPE_COMMAND));
         if (!ops) {
            mtx_unlock(&edev->submit_mutex);
            return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
         }
      } else {
         memset(stack_ops, 0, sizeof(stack_ops[0]) * bind_count);
      }

      const struct epi_bind_entry *binds =
         static_cast<const struct epi_bind_entry *>(sub->binds.data);
      for (unsigned i = 0; i < bind_count; ++i) {
         const struct epi_bind_entry *b = &binds[i];
         if (b->hAllocation != 0) {
            ops[i].OperationType = D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP;
            ops[i].Map.BaseAddress = b->dst_va;
            ops[i].Map.SizeInBytes = b->size;
            ops[i].Map.hAllocation = b->hAllocation;
            ops[i].Map.AllocationOffsetInBytes = b->bo_offset;
            ops[i].Map.AllocationSizeInBytes = b->alloc_size ? b->alloc_size : b->size;
         } else {
            ops[i].OperationType = D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP;
            ops[i].Unmap.BaseAddress = b->dst_va;
            ops[i].Unmap.SizeInBytes = b->size;
            if (b->mapped_zero)
               ops[i].Unmap.Protection.Zero = 1;
            else
               ops[i].Unmap.Protection.NoAccess = 1;
         }
      }

      NTSTATUS st = epi_update_gpu_va(edev, ops, bind_count, &fence_val);
      if (ops != stack_ops)
         vk_free(&dev->vk.alloc, ops);
      if (!NT_SUCCESS(st)) {
         mtx_unlock(&edev->submit_mutex);
         return vk_device_set_lost(&dev->vk, "D3DKMTUpdateGpuVirtualAddress(ops=%u) failed 0x%08x",
                                   bind_count, (unsigned)st);
      }

      /* Wait for VidMm page table updates + SMMU TLB flush to complete before
       * running dependent IB1s or signaling vk_sync objects.
       */
      VkResult wr = epi_wait_fence_val(edev, fence_val, UINT64_MAX);
      if (wr != VK_SUCCESS) {
         mtx_unlock(&edev->submit_mutex);
         return vk_device_set_lost(&dev->vk, "wait for sparse VA update fence %llu failed (%d)",
                                   (unsigned long long)fence_val, (int)wr);
      }
   }

   if (count > 0 || bind_count == 0) {
      struct epi_submit_entry *entries =
         static_cast<struct epi_submit_entry *>(sub->entries.data);
      bool submitted_any = false;
      NTSTATUS submit_err = 0;
      uint64_t err_va = 0;
      uint32_t err_bytes = 0;

      for (unsigned i = 0; i < count; ++i) {
         D3DKMT_SUBMITCOMMAND sc = {};
         sc.Commands = entries[i].gpuva;
         sc.CommandLength = entries[i].size;
         sc.BroadcastContextCount = 1;
         sc.BroadcastContext[0] = edev->hContext;
         NTSTATUS st = D3DKMTSubmitCommand(&sc);
         if (!NT_SUCCESS(st)) {
            submit_err = st;
            err_va = entries[i].gpuva;
            err_bytes = entries[i].size;
            break;
         }
         submitted_any = true;
      }

      if (submit_err == 0 || submitted_any) {
         uint64_t next_fence = edev->render_fence_val + 1;
         D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {};
         sig.ObjectCount = 1;
         sig.ObjectHandleArray = &edev->hRenderFence;
         sig.BroadcastContextCount = 1;
         sig.BroadcastContextArray = &edev->hContext;
         sig.MonitoredFenceValueArray = &next_fence;
         NTSTATUS st = D3DKMTSignalSynchronizationObjectFromGpu2(&sig);
         if (NT_SUCCESS(st)) {
            edev->render_fence_val = next_fence;
            fence_val = next_fence;
         } else {
            if (submitted_any)
               p_atomic_set(&edev->gpu_fence_broken, 1);
            mtx_unlock(&edev->submit_mutex);
            if (submit_err != 0)
               return vk_device_set_lost(&dev->vk, "D3DKMTSubmitCommand(va=0x%llx, bytes=%u) failed 0x%08x",
                                         (unsigned long long)err_va, err_bytes, (unsigned)submit_err);
            return vk_device_set_lost(&dev->vk, "D3DKMTSignalSynchronizationObjectFromGpu2 failed 0x%08x",
                                      (unsigned)st);
         }
      }

      if (submit_err != 0) {
         mtx_unlock(&edev->submit_mutex);
         return vk_device_set_lost(&dev->vk, "D3DKMTSubmitCommand(va=0x%llx, bytes=%u) failed 0x%08x",
                                   (unsigned long long)err_va, err_bytes, (unsigned)submit_err);
      }
   }
   mtx_unlock(&edev->submit_mutex);

   epi_reap_zombies(edev, false);

   p_atomic_set(&queue->fence, (int)(uint32_t)fence_val);

   for (uint32_t i = 0; i < signal_count; ++i) {
      struct vk_epi_syncobj *s = container_of(signals[i].sync, struct vk_epi_syncobj, vk);
      mtx_lock(&s->lock);
      s->signaled = true;
      s->fence_val = fence_val;
      mtx_unlock(&s->lock);
   }

   return VK_SUCCESS;
}

static VkResult
epi_queue_wait_fence(struct tu_queue *queue, uint32_t fence, uint64_t timeout_ns)
{
   struct epi_device *edev = static_cast<struct epi_device *>(queue->device->epi_dev);
   if (!edev)
      return VK_ERROR_DEVICE_LOST;
   return epi_wait_fence_val(edev, (uint64_t)fence, timeout_ns);
}

static VkResult
epi_sparse_vma_init(struct tu_device *dev, struct vk_object_base *base,
                    struct tu_sparse_vma *out_vma, uint64_t *out_iova,
                    enum tu_sparse_vma_flags flags, uint64_t size,
                    uint64_t align, uint64_t client_iova)
{
   (void)base;
   (void)align;

   struct epi_device *edev = static_cast<struct epi_device *>(dev->epi_dev);
   if (!edev)
      return vk_error(dev, VK_ERROR_DEVICE_LOST);

   const uint64_t va_start = dev->physical_device->va_start ? dev->physical_device->va_start : 0x100000000ull;
   const uint64_t va_size = dev->physical_device->va_size ? dev->physical_device->va_size : ((1ull << 36) - va_start);

   uint64_t alloc_size = align64(size ? size : 65536ull, 65536ull);
   if (alloc_size == 0 || alloc_size > va_size)
      return vk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   D3DDDI_RESERVEGPUVIRTUALADDRESS r = {};
   r.hAdapter = edev->hAdapter;
   r.BaseAddress = (flags & TU_SPARSE_VMA_REPLAYABLE) ? client_iova : 0;
   if (r.BaseAddress == 0) {
      r.MinimumAddress = va_start;
      r.MaximumAddress = va_start + va_size - 65536ull;
   }
   r.Size = alloc_size;
   r.Reserved0 = 0;

   NTSTATUS st = D3DKMTReserveGpuVirtualAddress(&r);
   if (!NT_SUCCESS(st) || r.VirtualAddress == 0) {
      mesa_loge("epinephrine: D3DKMTReserveGpuVirtualAddress(size=0x%llx, base=0x%llx) failed 0x%08x",
                (unsigned long long)alloc_size, (unsigned long long)r.BaseAddress, (unsigned)st);
      return vk_error(dev, r.BaseAddress ? VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS
                                         : VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   /* For TU_SPARSE_VMA_MAP_ZERO (sparseResidency* / PRR): WDDM 2.x reserves VA ranges as NoAccess
    * (D3DDDI_RESERVEGPUVIRTUALADDRESS::ReservationType is deprecated/Reserved0), so immediately commit
    * D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP with Protection.Zero = 1 to bind all unmapped pages to the
    * KMD PRR zero page before returning the VMA.
    */
   const bool mapped_zero = (flags & TU_SPARSE_VMA_MAP_ZERO) != 0;
   if (mapped_zero) {
      D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION op = {};
      op.OperationType = D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP;
      op.Unmap.BaseAddress = r.VirtualAddress;
      op.Unmap.SizeInBytes = alloc_size;
      op.Unmap.Protection.Zero = 1;

      mtx_lock(&edev->submit_mutex);
      uint64_t fence_val = 0;
      st = epi_update_gpu_va(edev, &op, 1, &fence_val);
      VkResult wr = NT_SUCCESS(st) ? epi_wait_fence_val(edev, fence_val, UINT64_MAX) : VK_ERROR_DEVICE_LOST;
      mtx_unlock(&edev->submit_mutex);

      if (!NT_SUCCESS(st) || wr != VK_SUCCESS) {
         mesa_loge("epinephrine: D3DKMTUpdateGpuVirtualAddress(MAP_ZERO va=0x%llx size=0x%llx) failed 0x%08x",
                   (unsigned long long)r.VirtualAddress, (unsigned long long)alloc_size, (unsigned)st);
         D3DKMT_FREEGPUVIRTUALADDRESS f = {};
         f.hAdapter = edev->hAdapter;
         f.BaseAddress = r.VirtualAddress;
         f.Size = alloc_size;
         D3DKMTFreeGpuVirtualAddress(&f);
         return vk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      }
   }

   out_vma->flags = flags;
   out_vma->epi.iova = r.VirtualAddress;
   out_vma->epi.size = alloc_size;
   out_vma->epi.mapped_zero = mapped_zero;
   *out_iova = r.VirtualAddress;
   return VK_SUCCESS;
}

static void
epi_sparse_vma_finish(struct tu_device *device, struct tu_sparse_vma *vma)
{
   if (!device || !vma || !vma->epi.iova || !vma->epi.size)
      return;

   struct epi_device *edev = static_cast<struct epi_device *>(device->epi_dev);
   if (edev) {
      mtx_lock(&edev->submit_mutex);
      uint64_t fv = edev->render_fence_val;
      bool fence_broken = (p_atomic_read(&edev->gpu_fence_broken) != 0);
      mtx_unlock(&edev->submit_mutex);

      VkResult wr = VK_SUCCESS;
      if (!fence_broken && fv > 0)
         wr = epi_wait_fence_val(edev, fv, UINT64_MAX);

      if (!fence_broken && wr == VK_SUCCESS) {
         D3DKMT_FREEGPUVIRTUALADDRESS f = {};
         f.hAdapter = edev->hAdapter;
         f.BaseAddress = vma->epi.iova;
         f.Size = vma->epi.size;
         D3DKMTFreeGpuVirtualAddress(&f);
      }
   }

   vma->epi.iova = 0;
   vma->epi.size = 0;
   vma->epi.mapped_zero = false;
}

static const struct tu_knl epi_knl_funcs = {
   .name = "epinephrine",
   .ib1_max_dwords = EPI_W5_MAX_IB_BYTES / sizeof(uint32_t),
   .device_init = epi_device_init,
   .device_finish = epi_device_finish,
   .device_get_gpu_timestamp = epi_device_get_gpu_timestamp,
   .device_get_suspend_count = epi_device_get_suspend_count,
   .device_check_status = epi_device_check_status,
   .submitqueue_new = epi_submitqueue_new,
   .submitqueue_close = epi_submitqueue_close,
   .bo_init = epi_bo_init,
   .bo_init_dmabuf = epi_bo_init_dmabuf,
   .bo_export_dmabuf = epi_bo_export_dmabuf,
   .bo_map = epi_bo_map,
   .bo_allow_dump = epi_bo_allow_dump,
   .bo_finish = epi_bo_finish,
   .submit_create = epi_submit_create,
   .submit_finish = epi_submit_finish,
   .submit_add_entries = epi_submit_add_entries,
   .submit_add_bind = epi_submit_add_bind,
   .queue_submit = epi_queue_submit,
   .queue_wait_fence = epi_queue_wait_fence,
   .sparse_vma_init = epi_sparse_vma_init,
   .sparse_vma_finish = epi_sparse_vma_finish,
};

VkResult
tu_knl_epinephrine_load(struct tu_instance *instance)
{
   D3DKMT_ENUMADAPTERS2 ea = {};
   NTSTATUS st = D3DKMTEnumAdapters2(&ea);
   if (!NT_SUCCESS(st) || ea.NumAdapters == 0)
      return VK_ERROR_INCOMPATIBLE_DRIVER;

   D3DKMT_ADAPTERINFO *list = static_cast<D3DKMT_ADAPTERINFO *>(
      vk_zalloc(&instance->vk.alloc, sizeof(*list) * ea.NumAdapters, 8,
                VK_SYSTEM_ALLOCATION_SCOPE_COMMAND));
   if (!list)
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);

   ea.pAdapters = list;
   st = D3DKMTEnumAdapters2(&ea);
   if (!NT_SUCCESS(st)) {
      vk_free(&instance->vk.alloc, list);
      return VK_ERROR_INCOMPATIBLE_DRIVER;
   }

   bool found = false;
   LUID found_luid = {};
   uint64_t found_heap = 0;
   struct epi_adapter_private_info found_info = {};

   for (ULONG i = 0; i < ea.NumAdapters; ++i) {
      struct epi_adapter_private_info info = {};
      D3DKMT_QUERYADAPTERINFO q = {};
      q.hAdapter = list[i].hAdapter;
      q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
      q.pPrivateDriverData = &info;
      q.PrivateDriverDataSize = sizeof(info);
      if (!found && NT_SUCCESS(D3DKMTQueryAdapterInfo(&q)) && info.magic == EPI_UMD_ADAPTER_MAGIC) {
         found = true;
         found_luid = list[i].AdapterLuid;
         found_info = info;

         D3DKMT_SEGMENTSIZEINFO seg = {};
         q.Type = KMTQAITYPE_GETSEGMENTSIZE;
         q.pPrivateDriverData = &seg;
         q.PrivateDriverDataSize = sizeof(seg);
         if (NT_SUCCESS(D3DKMTQueryAdapterInfo(&q)))
            found_heap = seg.SharedSystemMemorySize;
      }
      D3DKMT_CLOSEADAPTER ca = { list[i].hAdapter };
      D3DKMTCloseAdapter(&ca);
   }
   vk_free(&instance->vk.alloc, list);

   if (!found)
      return VK_ERROR_INCOMPATIBLE_DRIVER;

   struct tu_physical_device *device = static_cast<struct tu_physical_device *>(
      vk_zalloc(&instance->vk.alloc, sizeof(*device), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE));
   if (!device)
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);

   struct epi_physical_device *epdev = static_cast<struct epi_physical_device *>(
      vk_zalloc(&instance->vk.alloc, sizeof(*epdev), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE));
   if (!epdev) {
      vk_free(&instance->vk.alloc, device);
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   epdev->adapter_luid = found_luid;
   epdev->vidmem_bytes = found_info.vidmem_bytes;
   epdev->wddm_version = found_info.wddm_version;

   device->instance = instance;
   device->epi_pdev = epdev;
   static_assert(sizeof(LUID) == VK_LUID_SIZE, "LUID size must match VK_LUID_SIZE");
   memcpy(device->luid, &found_luid, VK_LUID_SIZE);
   device->luid_valid = true;
   device->local_fd = -1;
   device->master_fd = -1;
   device->kgsl_dma_fd = -1;

   /* Query dynamic GPU/SoC capabilities via EPI_ESCAPE_QUERY_GPU_INFO (v20.0.2.198+).
    * Seamless fallback to hardcoded SM7325 / Adreno 642L defaults on older KMDs (e.g. v197).
    */
   struct epi_escape_gpu_info gpu_info = {};
   bool have_gpu_info = false;
   {
      D3DKMT_OPENADAPTERFROMLUID oa = {};
      oa.AdapterLuid = found_luid;
      if (NT_SUCCESS(D3DKMTOpenAdapterFromLuid(&oa)) && oa.hAdapter) {
         gpu_info.magic = EPI_ESCAPE_MAGIC;
         gpu_info.op = EPI_ESCAPE_QUERY_GPU_INFO;
         gpu_info.struct_version = EPI_ESCAPE_GPU_INFO_VERSION;
         gpu_info.struct_bytes = sizeof(gpu_info);

         D3DKMT_ESCAPE esc = {};
         esc.hAdapter = oa.hAdapter;
         esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
         esc.pPrivateDriverData = &gpu_info;
         esc.PrivateDriverDataSize = sizeof(gpu_info);

         NTSTATUS esc_st = D3DKMTEscape(&esc);
         if (NT_SUCCESS(esc_st) &&
             gpu_info.magic == EPI_ESCAPE_MAGIC &&
             gpu_info.op == EPI_ESCAPE_QUERY_GPU_INFO &&
             gpu_info.chip_id != 0) {
            have_gpu_info = true;
         }

         D3DKMT_CLOSEADAPTER ca = { oa.hAdapter };
         D3DKMTCloseAdapter(&ca);
      }
   }

   uint32_t chip_id = 0x06030500u;
   uint32_t gpu_id = 635u;
   uint32_t gmem_size = 512u * 1024u;
   uint64_t gmem_base = 0x01000000ull;
   uint32_t ccu_count = 2u;
   uint32_t va_bits = 36u;

   if (have_gpu_info) {
      chip_id = gpu_info.chip_id;
      if (gpu_info.gpu_id != 0)
         gpu_id = gpu_info.gpu_id;
      if (gpu_info.gmem_size_bytes != 0)
         gmem_size = gpu_info.gmem_size_bytes;
      if (gpu_info.gmem_base != 0)
         gmem_base = gpu_info.gmem_base;
      if (gpu_info.ccu_count != 0)
         ccu_count = gpu_info.ccu_count;
      if (gpu_info.va_bits >= 36u && gpu_info.va_bits <= 48u)
         va_bits = gpu_info.va_bits;

      epdev->max_freq_hz = gpu_info.max_freq_hz;
      epdev->features = gpu_info.features;
      epdev->soc_id = gpu_info.soc_id;
      epdev->panel_id = gpu_info.panel_id;
      epdev->has_kmd_gpu_info = true;

      mesa_logi("epinephrine: KMD GPU info chip_id=0x%08x gpu_id=%u gmem=%uKB features=0x%x prr=%u",
                chip_id, gpu_id, gmem_size / 1024u, gpu_info.features,
                (unsigned)((gpu_info.features & EPI_GPU_FEAT_SPARSE_PRR) != 0));
   }

   epdev->ccu_count = ccu_count;
   epdev->va_bits = va_bits;

   device->dev_id.gpu_id = gpu_id;
   device->dev_id.chip_id = chip_id;
   fd_dev_check_gmem_size(&device->dev_id, gmem_size);
   device->gmem_size = debug_get_num_option("TU_GMEM", gmem_size);
   device->gmem_base = gmem_base;
   device->uche_trap_base = 0x1fffffffff000ull;

   device->has_gpu_timestamp = true;
   device->submitqueue_priority_count = 1;

   device->timeline_type = vk_sync_timeline_get_type(&vk_epi_sync_type);
   device->sync_types[0] = &vk_epi_sync_type;
   device->sync_types[1] = &device->timeline_type.sync;
   device->sync_types[2] = NULL;

   /* BOs are system memory: with GpuMmu, VidMm maps aperture-only allocations straight into the page tables and
    * neither the size nor the commit limit of the aperture segment applies. Turnip checks this size against all
    * the memory of the process, and DWM keeps an image for every surface of every window, so a small fixed heap
    * makes it fail with VK_ERROR_OUT_OF_DEVICE_MEMORY (DWM then exits with STATUS_FATAL_MEMORY_EXHAUSTION).
    */
   device->heap.size = found_heap ? found_heap : tu_get_system_heap_size(device);
   device->heap.flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

   device->has_set_iova = true;
   device->has_iova_align = false;
   device->has_cached_coherent_memory = false;
   device->has_cached_non_coherent_memory = false;
   device->has_sparse = true;
   device->has_sparse_prr = have_gpu_info && ((gpu_info.features & EPI_GPU_FEAT_SPARSE_PRR) != 0);
   device->has_lazy_bos = false;
   device->va_start = 0x100000000ull;
   device->va_size = (1ull << va_bits) - device->va_start;
   device->has_preemption = false;
   device->is_perf_cntr_selectable = false;

   if (chip_id == 0x06030500u) {
      device->ubwc_config.highest_bank_bit = 14;
      device->ubwc_config.bank_swizzle_levels = 0x6;
      device->ubwc_config.macrotile_mode = FDL_MACROTILE_8_CHANNEL;
   } else {
      device->ubwc_config.highest_bank_bit = 0;
      device->ubwc_config.bank_swizzle_levels = ~0u;
      device->ubwc_config.macrotile_mode = FDL_MACROTILE_INVALID;
   }

   instance->knl = &epi_knl_funcs;

   VkResult result = tu_physical_device_init(device, instance);
   if (result != VK_SUCCESS) {
      vk_free(&instance->vk.alloc, epdev);
      vk_free(&instance->vk.alloc, device);
      return result;
   }

   list_addtail(&device->vk.link, &instance->vk.physical_devices.list);
   return VK_SUCCESS;
}
