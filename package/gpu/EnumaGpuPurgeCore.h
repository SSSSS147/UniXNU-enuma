// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C helper for non-blocking Jetsam GPU cache reclaim throttling and stats.
#ifndef ENUMA_GPU_PURGE_CORE_H
#define ENUMA_GPU_PURGE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_GPU_PURGE_MIN_INTERVAL_NS 250000000ULL /* 250 ms cooldown */
#define ENUMA_GPU_PURGE_MAX_BATCH       64u

struct enuma_gpu_purge_state {
    uint64_t last_run_ns;
    uint64_t calls;
    uint64_t reclaimed_objs;
    uint64_t reclaimed_bytes;
    uint64_t busy_skips;
    uint64_t throttled_skips;
};

static inline bool enuma_gpu_purge_should_run(struct enuma_gpu_purge_state *st,
                                              uint64_t now_ns,
                                              uint64_t min_interval_ns)
{
    if (!st) return false;
    if (st->last_run_ns != 0ULL && now_ns >= st->last_run_ns &&
        (now_ns - st->last_run_ns) < min_interval_ns) {
        st->throttled_skips++;
        return false;
    }
    return true;
}

static inline void enuma_gpu_purge_record(struct enuma_gpu_purge_state *st,
                                          uint64_t now_ns,
                                          uint64_t objs,
                                          uint64_t bytes,
                                          bool lock_busy)
{
    if (!st) return;
    if (lock_busy) {
        /* Do NOT advance last_run_ns when try_lock failed so next pressure can retry immediately. */
        st->busy_skips++;
        return;
    }
    st->last_run_ns = now_ns;
    st->calls++;
    st->reclaimed_objs += objs;
    st->reclaimed_bytes += bytes;
}

static inline uint32_t enuma_gpu_purge_clamp_batch(uint32_t avail, uint32_t max_batch)
{
    if (avail == 0u || max_batch == 0u) return 0u;
    return (avail > max_batch) ? max_batch : avail;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_GPU_PURGE_CORE_H */
