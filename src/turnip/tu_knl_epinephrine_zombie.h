/*
 * FIFO deferred-destruction zombie BO queue for Epinephrine WDDM 2.3 Turnip backend.
 * SPDX-License-Identifier: MIT
 *
 * Pure C/C++ ring buffer with zero OS/D3DKMT dependencies so it can be unit-tested
 * directly on the host (tools/smmu_test/turnip_zombie_test.cxx).
 */
#ifndef TU_KNL_EPINEPHRINE_ZOMBIE_H
#define TU_KNL_EPINEPHRINE_ZOMBIE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

struct epi_zombie_bo {
   uint32_t hAlloc;
   uint64_t fence;
   uint64_t size;
   bool mapped;
};

struct epi_zombie_queue {
   struct epi_zombie_bo *entries;
   size_t cap;
   size_t head;
   size_t count;
   uint64_t total_bytes;
   uint64_t last_fence;
};

static inline void
epi_zombie_queue_init(struct epi_zombie_queue *q)
{
   memset(q, 0, sizeof(*q));
}

static inline void
epi_zombie_queue_fini(struct epi_zombie_queue *q)
{
   free(q->entries);
   memset(q, 0, sizeof(*q));
}

static inline const struct epi_zombie_bo *
epi_zombie_queue_peek_head(const struct epi_zombie_queue *q)
{
   if (q->count == 0)
      return NULL;
   return &q->entries[q->head];
}

static inline const struct epi_zombie_bo *
epi_zombie_queue_peek_tail(const struct epi_zombie_queue *q)
{
   if (q->count == 0)
      return NULL;
   size_t tail = (q->head + q->count - 1u) % q->cap;
   return &q->entries[tail];
}

static inline bool
epi_zombie_queue_push(struct epi_zombie_queue *q,
                      uint32_t hAlloc,
                      uint64_t fence,
                      uint64_t size,
                      bool mapped)
{
   if (q->count == q->cap) {
      size_t new_cap = q->cap ? (q->cap * 2u) : 64u;
      if (new_cap < q->cap || new_cap > ((size_t)-1) / sizeof(struct epi_zombie_bo))
         return false;
      struct epi_zombie_bo *new_entries = (struct epi_zombie_bo *)malloc(new_cap * sizeof(*new_entries));
      if (!new_entries)
         return false;
      if (q->count > 0) {
         size_t first = q->cap - q->head;
         if (first > q->count)
            first = q->count;
         memcpy(new_entries, q->entries + q->head, first * sizeof(*new_entries));
         if (q->count > first)
            memcpy(new_entries + first, q->entries, (q->count - first) * sizeof(*new_entries));
      }
      free(q->entries);
      q->entries = new_entries;
      q->cap = new_cap;
      q->head = 0;
   }

   /* Preserve monotonic non-decreasing fence order even if two threads snapshot
    * render_fence_val and acquire zombie_mutex out of order. */
   if (fence < q->last_fence)
      fence = q->last_fence;
   else
      q->last_fence = fence;

   size_t idx = (q->head + q->count) % q->cap;
   q->entries[idx].hAlloc = hAlloc;
   q->entries[idx].fence = fence;
   q->entries[idx].size = size;
   q->entries[idx].mapped = mapped;
   q->count++;
   q->total_bytes += size;
   return true;
}

static inline size_t
epi_zombie_queue_pop_completed(struct epi_zombie_queue *q,
                               uint64_t completed_fence,
                               struct epi_zombie_bo *out,
                               size_t max_out)
{
   size_t popped = 0;
   while (q->count > 0 && popped < max_out) {
      const struct epi_zombie_bo *front = &q->entries[q->head];
      if (front->fence > completed_fence)
         break;
      out[popped++] = *front;
      q->total_bytes = (q->total_bytes >= front->size) ? (q->total_bytes - front->size) : 0;
      q->head = (q->head + 1u) % q->cap;
      q->count--;
   }
   return popped;
}

static inline size_t
epi_zombie_queue_pop_all(struct epi_zombie_queue *q,
                         struct epi_zombie_bo *out,
                         size_t max_out)
{
   size_t popped = 0;
   while (q->count > 0 && popped < max_out) {
      const struct epi_zombie_bo *front = &q->entries[q->head];
      out[popped++] = *front;
      q->total_bytes = (q->total_bytes >= front->size) ? (q->total_bytes - front->size) : 0;
      q->head = (q->head + 1u) % q->cap;
      q->count--;
   }
   return popped;
}

static inline bool
epi_zombie_queue_needs_pressure_wait(const struct epi_zombie_queue *q,
                                     size_t max_count,
                                     uint64_t max_bytes,
                                     uint64_t *out_wait_fence)
{
   if (q->count <= 1u)
      return false;
   if (q->count < max_count && q->total_bytes < max_bytes)
      return false;
   *out_wait_fence = q->entries[q->head].fence;
   return *out_wait_fence > 0;
}

#ifdef __cplusplus
}
#endif

#endif /* TU_KNL_EPINEPHRINE_ZOMBIE_H */
