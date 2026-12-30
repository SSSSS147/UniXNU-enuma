/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "EnumaGpuPurgeCore.h"

static void test_null_and_zero_guards(void)
{
    assert(!enuma_gpu_purge_should_run(NULL, 100ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    enuma_gpu_purge_record(NULL, 100ULL, 1u, 4096u, false);
    assert(enuma_gpu_purge_clamp_batch(0u, 64u) == 0u);
    assert(enuma_gpu_purge_clamp_batch(10u, 0u) == 0u);
    assert(enuma_gpu_purge_clamp_batch(10u, 64u) == 10u);
    assert(enuma_gpu_purge_clamp_batch(128u, ENUMA_GPU_PURGE_MAX_BATCH) == 64u);
}

static void test_throttle_and_busy_skip(void)
{
    struct enuma_gpu_purge_state st;
    memset(&st, 0, sizeof(st));

    const uint64_t t0 = 1000000000ULL;
    /* First call always runs. */
    assert(enuma_gpu_purge_should_run(&st, t0, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    /* Busy try_lock must NOT advance last_run_ns. */
    enuma_gpu_purge_record(&st, t0, 0u, 0u, true);
    assert(st.busy_skips == 1u && st.calls == 0u && st.last_run_ns == 0ULL);

    /* Immediate retry after busy skip is allowed. */
    assert(enuma_gpu_purge_should_run(&st, t0 + 1000ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    enuma_gpu_purge_record(&st, t0 + 1000ULL, 12u, 12ULL * 65536ULL, false);
    assert(st.calls == 1u && st.reclaimed_objs == 12u && st.reclaimed_bytes == 786432ULL);

    /* Within 250 ms cooldown -> throttled. */
    assert(!enuma_gpu_purge_should_run(&st, t0 + 100000000ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(st.throttled_skips == 1u);

    /* After 250 ms cooldown -> runs again and accumulates stats. */
    const uint64_t t1 = t0 + 1000ULL + ENUMA_GPU_PURGE_MIN_INTERVAL_NS;
    assert(enuma_gpu_purge_should_run(&st, t1, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    enuma_gpu_purge_record(&st, t1, 5u, 5ULL * 4096ULL, false);
    assert(st.calls == 2u && st.reclaimed_objs == 17u && st.reclaimed_bytes == 786432ULL + 20480ULL);
}

int main(void)
{
    test_null_and_zero_guards();
    test_throttle_and_busy_skip();
    printf("PASS: test_gpu_purge\n");
    return 0;
}
