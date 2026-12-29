// SPDX-License-Identifier: MIT
// Host unit test for Turnip Epinephrine deferred BO destruction queue (tu_knl_epinephrine_zombie.h).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>

#include "../../src/turnip/tu_knl_epinephrine_zombie.h"

static void test_basic_fifo_and_fence_gating()
{
    epi_zombie_queue q;
    epi_zombie_queue_init(&q);

    assert(epi_zombie_queue_peek_head(&q) == NULL);
    assert(epi_zombie_queue_peek_tail(&q) == NULL);
    assert(q.count == 0 && q.total_bytes == 0);

    // Enqueue 3 BOs tagged with in-flight fences 10, 10, 12.
    assert(epi_zombie_queue_push(&q, 0x101u, 10, 4096, true));
    assert(epi_zombie_queue_push(&q, 0x102u, 10, 8192, false));
    assert(epi_zombie_queue_push(&q, 0x103u, 12, 16384, true));
    assert(q.count == 3);
    assert(q.total_bytes == 4096 + 8192 + 16384);
    assert(epi_zombie_queue_peek_head(&q)->hAlloc == 0x101u);
    assert(epi_zombie_queue_peek_tail(&q)->hAlloc == 0x103u);

    // While GPU is at fence 9, NOTHING may be reaped!
    epi_zombie_bo out[8];
    assert(epi_zombie_queue_pop_completed(&q, 9, out, 8) == 0);
    assert(q.count == 3);

    // GPU reaches fence 10: 0x101 and 0x102 reap in FIFO order; 0x103 stays deferred.
    assert(epi_zombie_queue_pop_completed(&q, 10, out, 8) == 2);
    assert(out[0].hAlloc == 0x101u && out[0].mapped == true && out[0].size == 4096);
    assert(out[1].hAlloc == 0x102u && out[1].mapped == false && out[1].size == 8192);
    assert(q.count == 1);
    assert(q.total_bytes == 16384);
    assert(epi_zombie_queue_peek_head(&q)->hAlloc == 0x103u);

    // GPU at fence 11: 0x103 still protected.
    assert(epi_zombie_queue_pop_completed(&q, 11, out, 8) == 0);
    assert(q.count == 1);

    // GPU reaches fence 12: 0x103 reaps cleanly.
    assert(epi_zombie_queue_pop_completed(&q, 12, out, 8) == 1);
    assert(out[0].hAlloc == 0x103u && out[0].mapped == true && out[0].size == 16384);
    assert(q.count == 0 && q.total_bytes == 0);

    epi_zombie_queue_fini(&q);
}

static void test_out_of_order_fence_monotonicity()
{
    epi_zombie_queue q;
    epi_zombie_queue_init(&q);

    // Thread B snapshots fence 101 and enters zombie_mutex first;
    // Thread A had snapped fence 100 and enters second.
    assert(epi_zombie_queue_push(&q, 0x201u, 101, 4096, false));
    assert(epi_zombie_queue_push(&q, 0x202u, 100, 4096, true));
    assert(epi_zombie_queue_peek_head(&q)->fence == 101);
    assert(epi_zombie_queue_peek_tail(&q)->fence == 101);

    // Neither is reaped at fence 100; both reap at fence 101.
    epi_zombie_bo out[4];
    assert(epi_zombie_queue_pop_completed(&q, 100, out, 4) == 0);
    assert(epi_zombie_queue_pop_completed(&q, 101, out, 4) == 2);
    assert(out[0].hAlloc == 0x201u);
    assert(out[1].hAlloc == 0x202u);
    assert(q.count == 0 && q.total_bytes == 0);

    epi_zombie_queue_fini(&q);
}

static void test_wraparound_growth_and_batched_reap()
{
    epi_zombie_queue q;
    epi_zombie_queue_init(&q);

    // Push 50, pop 40 to advance head near end of initial 64-entry ring, then push 200 to force wrap + realloc.
    uint32_t nextHandle = 1;
    uint64_t nextFence = 1;
    std::vector<uint32_t> expected;

    for (int i = 0; i < 50; ++i) {
        assert(epi_zombie_queue_push(&q, nextHandle, nextFence, 4096, (nextHandle & 1u) != 0));
        expected.push_back(nextHandle);
        ++nextHandle;
        ++nextFence;
    }

    epi_zombie_bo batch[7];
    size_t consumed = 0;
    while (consumed < 40) {
        size_t n = epi_zombie_queue_pop_completed(&q, 40, batch, 7);
        assert(n > 0);
        for (size_t i = 0; i < n; ++i) {
            assert(batch[i].hAlloc == expected[consumed]);
            assert(batch[i].mapped == ((expected[consumed] & 1u) != 0));
            ++consumed;
        }
    }
    assert(q.count == 10);
    assert(q.total_bytes == 10u * 4096u);

    // Force wrap-around and multiple doublings (64 -> 128 -> 256 -> 512).
    for (int i = 0; i < 400; ++i) {
        assert(epi_zombie_queue_push(&q, nextHandle, nextFence, 8192, (nextHandle & 1u) != 0));
        expected.push_back(nextHandle);
        ++nextHandle;
        if ((i % 3) == 0) ++nextFence;
    }
    assert(q.count == 410);
    assert(q.total_bytes == 10u * 4096u + 400u * 8192u);
    assert(q.cap >= 512);

    // Drain everything via batched pop_completed and verify exact FIFO order.
    while (q.count > 0) {
        size_t n = epi_zombie_queue_pop_completed(&q, nextFence + 10, batch, 7);
        assert(n > 0);
        for (size_t i = 0; i < n; ++i) {
            assert(batch[i].hAlloc == expected[consumed]);
            assert(batch[i].mapped == ((expected[consumed] & 1u) != 0));
            ++consumed;
        }
    }
    assert(consumed == expected.size());
    assert(q.total_bytes == 0);

    epi_zombie_queue_fini(&q);
}

static void test_pressure_wait_and_pop_all()
{
    epi_zombie_queue q;
    epi_zombie_queue_init(&q);

    uint64_t waitFence = 0;
    // A single giant BO (> max_bytes) should NOT trigger pressure wait (count <= 1).
    assert(epi_zombie_queue_push(&q, 0x301u, 50, 256ULL << 20, false));
    assert(!epi_zombie_queue_needs_pressure_wait(&q, 256, 128ULL << 20, &waitFence));

    // A second BO now triggers pressure wait on ONLY the oldest fence (50), not newer fence (55).
    assert(epi_zombie_queue_push(&q, 0x302u, 55, 4096, true));
    assert(epi_zombie_queue_needs_pressure_wait(&q, 256, 128ULL << 20, &waitFence));
    assert(waitFence == 50);

    // Pop all (device finish drain path).
    epi_zombie_bo out[4];
    assert(epi_zombie_queue_pop_all(&q, out, 4) == 2);
    assert(out[0].hAlloc == 0x301u && out[1].hAlloc == 0x302u);
    assert(q.count == 0 && q.total_bytes == 0);

    // Count threshold check.
    for (uint32_t i = 0; i < 4; ++i) {
        assert(epi_zombie_queue_push(&q, 0x400u + i, 100 + i, 4096, false));
    }
    waitFence = 0;
    assert(epi_zombie_queue_needs_pressure_wait(&q, 4, 128ULL << 20, &waitFence));
    assert(waitFence == 100);

    epi_zombie_queue_fini(&q);
}

static void test_stress_10000_jobs_zero_premature_unmap()
{
    // Simulates 10,000 async GPU submits (Job #9,760 scenario) with 3 frames in flight:
    // verifies no BO is ever destroyed while its submit fence > completed_fence.
    epi_zombie_queue q;
    epi_zombie_queue_init(&q);

    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t totalDestroyed = 0;
    epi_zombie_bo batch[32];

    for (uint32_t job = 1; job <= 10000; ++job) {
        submitted = job;
        // Free 2 internal BOs (e.g. autotune suballoc + vis_stream) while job is in flight.
        assert(epi_zombie_queue_push(&q, job * 2u, submitted, 131072, true));
        assert(epi_zombie_queue_push(&q, job * 2u + 1u, submitted, 65536, false));

        // GPU lags by 3 submits (3-slot async pipeline).
        if (job > 3) {
            completed = job - 3;
            for (;;) {
                size_t n = epi_zombie_queue_pop_completed(&q, completed, batch, 32);
                if (n == 0) break;
                for (size_t i = 0; i < n; ++i) {
                    // Critical invariant: NEVER evict/destroy while GPU might still execute it!
                    assert(batch[i].fence <= completed);
                    ++totalDestroyed;
                }
            }
        }
    }

    // Drain final 3 in-flight jobs.
    completed = submitted;
    for (;;) {
        size_t n = epi_zombie_queue_pop_completed(&q, completed, batch, 32);
        if (n == 0) break;
        for (size_t i = 0; i < n; ++i) {
            assert(batch[i].fence <= completed);
            ++totalDestroyed;
        }
    }

    assert(totalDestroyed == 20000);
    assert(q.count == 0 && q.total_bytes == 0);
    epi_zombie_queue_fini(&q);
}

int main()
{
    test_basic_fifo_and_fence_gating();
    test_out_of_order_fence_monotonicity();
    test_wraparound_growth_and_batched_reap();
    test_pressure_wait_and_pop_all();
    test_stress_10000_jobs_zero_premature_unmap();
    printf("turnip_zombie_test: ALL PASS\n");
    return 0;
}
