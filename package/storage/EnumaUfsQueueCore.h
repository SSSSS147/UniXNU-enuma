/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C core for Xiaomi Pad 5 Pro 5G (enuma, SM8250-AC) UFSHCI 3.0
 * 31-slot concurrent zero-copy PRDT queue management.
 *
 * Adapted from:
 *   - nx789j-hakios-ios26 @ redwood_ufshc.c (31-slot pool, write fairness cap)
 *   - Kerfand-UniXNU-fuxi @ ShengUfs.patch (WC UTRL/UCD, 192-PRD zero-copy,
 *     non-coherent cache op ordering)
 *   - UniXNU-sheng @ RootCommands.h (FIFO slot fairness, BUSY/TASK_SET_FULL retry)
 */
#ifndef ENUMA_UFS_QUEUE_CORE_H
#define ENUMA_UFS_QUEUE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_UFS_MAX_SLOTS         32u
#define ENUMA_UFS_ADMIN_SLOT        0u
#define ENUMA_UFS_UCD_STRIDE        4096u
#define ENUMA_UFS_RSP_OFFSET        512u
#define ENUMA_UFS_PRDT_OFFSET       1024u
#define ENUMA_UFS_MAX_PRDS          ((ENUMA_UFS_UCD_STRIDE - ENUMA_UFS_PRDT_OFFSET) / 16u) /* 192 */
#define ENUMA_UFS_PRD_MAX_BYTES     (256u * 1024u)
#define ENUMA_UFS_PAGE_BYTES        4096u
/* Cap per-slot transfer at ENUMA_UFS_MAX_PRDS * 4 KiB (768 KiB) so worst-case
 * 4 KiB page fragmentation (256 segments/MiB) never overflows 192 PRDT entries. */
#define ENUMA_UFS_XFER_MAX_BYTES    (ENUMA_UFS_MAX_PRDS * ENUMA_UFS_PAGE_BYTES)

#define ENUMA_UFS_DIR_NONE          0u
#define ENUMA_UFS_DIR_WRITE         1u
#define ENUMA_UFS_DIR_READ          2u

#define ENUMA_UFS_SCSI_GOOD         0x00u
#define ENUMA_UFS_SCSI_CHECK_COND   0x02u
#define ENUMA_UFS_SCSI_BUSY         0x08u
#define ENUMA_UFS_SCSI_TASK_FULL    0x28u

#define ENUMA_UFS_UPIU_CMD_RSP      0x21u
#define ENUMA_UFS_UPIU_QUERY_RSP    0x36u
#define ENUMA_UFS_RSP_UNDERFLOW     0x20u
#define ENUMA_UFS_RSP_OVERFLOW      0x40u

#define ENUMA_UFS_FATAL_IS_MASK     (0x00071880u) /* UIC/DFES/UTPES/HCFES/HCS/SBF matching SM8250-AC */
#define ENUMA_UFS_WAIT_QD_SLEEP     16u

enum enuma_ufs_wait_mode {
    ENUMA_UFS_WAIT_MODE_PACED = 0,
    ENUMA_UFS_WAIT_MODE_SPIN  = 1,
    ENUMA_UFS_WAIT_MODE_SLEEP = 2,
};

enum enuma_ufs_wait_step {
    ENUMA_UFS_WAIT_PAUSE = 0,
    ENUMA_UFS_WAIT_SPIN  = 1,
    ENUMA_UFS_WAIT_SLEEP = 2,
};

struct enuma_ufs_rsp_info {
    uint32_t ocs;
    uint8_t  upiu_type;
    uint8_t  response;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  task_tag;
    uint8_t  scsi_status;
    uint32_t residual;
    uint8_t  sense_key;
    uint8_t  asc;
    uint8_t  ascq;
    bool     has_sense;
    bool     ok;
};

struct enuma_ufs_prdt_entry {
    uint32_t base_lo;
    uint32_t base_hi;
    uint32_t reserved;
    uint32_t byte_count_m1; /* bytes - 1 */
};

struct enuma_ufs_dma_limits {
    uint64_t owned_base;
    uint64_t owned_end;
    uint64_t dma_limit;
};

static inline uint32_t enuma_ufs_write_slot_cap(uint32_t pool_slots)
{
    if (pool_slots == 0u) return 0u;
    uint32_t cap = pool_slots / 2u;
    if (cap == 0u) cap = 1u;
    if (cap > 16u) cap = 16u;
    return cap;
}

static inline uint32_t enuma_ufs_pool_mask(uint32_t total_slots)
{
    if (total_slots > ENUMA_UFS_MAX_SLOTS) total_slots = ENUMA_UFS_MAX_SLOTS;
    if (total_slots <= 1u) return 0u;
    uint32_t mask = 0u;
    for (uint32_t s = 1u; s < total_slots; ++s) {
        mask |= (1u << s);
    }
    return mask;
}

/*
 * Build zero-copy PRDT entries directly into WC descriptor memory.
 * Returns number of PRD entries written (1..ENUMA_UFS_MAX_PRDS),
 * or 0 if the buffer must fall back to bounce-buffer DMA.
 */
static inline uint32_t enuma_ufs_build_prdt(
    uint64_t va,
    uint64_t bytes,
    const struct enuma_ufs_dma_limits *lim,
    uint64_t (*vtophys_fn)(void *ctx, uint64_t va),
    void *ctx,
    volatile uint32_t *prdt_words)
{
    if (!lim || !vtophys_fn || !prdt_words) return 0u;
    if (!bytes || (va & (ENUMA_UFS_PAGE_BYTES - 1u)) != 0u ||
        (bytes & (ENUMA_UFS_PAGE_BYTES - 1u)) != 0u ||
        bytes > ENUMA_UFS_XFER_MAX_BYTES) {
        return 0u;
    }

    uint32_t count = 0u;
    uint64_t cur_pa = 0u;
    uint64_t cur_len = 0u;

    for (uint64_t off = 0u; off < bytes; off += ENUMA_UFS_PAGE_BYTES) {
        uint64_t pa = vtophys_fn(ctx, va + off);
        if (!pa || (pa & (ENUMA_UFS_PAGE_BYTES - 1u)) != 0u) return 0u;
        if (pa < lim->owned_base || pa >= lim->owned_end ||
            (lim->owned_end - pa) < ENUMA_UFS_PAGE_BYTES) {
            return 0u;
        }
        if (pa >= lim->dma_limit || (lim->dma_limit - pa) < ENUMA_UFS_PAGE_BYTES) {
            return 0u;
        }

        if (cur_len != 0u &&
            pa == cur_pa + cur_len &&
            (cur_len + ENUMA_UFS_PAGE_BYTES) <= ENUMA_UFS_PRD_MAX_BYTES) {
            cur_len += ENUMA_UFS_PAGE_BYTES;
        } else {
            if (cur_len != 0u) {
                if (count >= ENUMA_UFS_MAX_PRDS) return 0u;
                prdt_words[count * 4u + 0u] = (uint32_t)(cur_pa & 0xffffffffULL);
                prdt_words[count * 4u + 1u] = (uint32_t)(cur_pa >> 32);
                prdt_words[count * 4u + 2u] = 0u;
                prdt_words[count * 4u + 3u] = (uint32_t)(cur_len - 1u);
                ++count;
            }
            cur_pa = pa;
            cur_len = ENUMA_UFS_PAGE_BYTES;
        }
    }

    if (cur_len != 0u) {
        if (count >= ENUMA_UFS_MAX_PRDS) return 0u;
        prdt_words[count * 4u + 0u] = (uint32_t)(cur_pa & 0xffffffffULL);
        prdt_words[count * 4u + 1u] = (uint32_t)(cur_pa >> 32);
        prdt_words[count * 4u + 2u] = 0u;
        prdt_words[count * 4u + 3u] = (uint32_t)(cur_len - 1u);
        ++count;
    }

    return count;
}

struct enuma_ufs_slot_pool {
    uint32_t total_slots;      /* 1..32, slot 0 reserved for admin/panic */
    uint32_t pool_slots;       /* total_slots - 1 */
    uint32_t valid_mask;       /* bits 1..(total_slots-1) minus quarantined */
    uint32_t free_mask;        /* free bits within valid_mask */
    uint32_t quarantined_mask; /* timed-out/fatal slots never reissued */
    uint32_t write_inflight;   /* active write slots */
    uint32_t write_cap;        /* max concurrent writes */
    uint32_t busy_count;       /* total active pooled slots */
    uint32_t peak_busy;        /* high-water mark */
    uint32_t next_hint;        /* round-robin hint in 1..total_slots-1 */
};

static inline void enuma_ufs_slot_pool_init(struct enuma_ufs_slot_pool *p, uint32_t total_slots)
{
    if (!p) return;
    if (total_slots > ENUMA_UFS_MAX_SLOTS) total_slots = ENUMA_UFS_MAX_SLOTS;
    if (total_slots < 1u) total_slots = 1u;
    p->total_slots = total_slots;
    p->pool_slots = total_slots - 1u;
    p->valid_mask = enuma_ufs_pool_mask(total_slots);
    p->free_mask = p->valid_mask;
    p->quarantined_mask = 0u;
    p->write_inflight = 0u;
    p->write_cap = enuma_ufs_write_slot_cap(p->pool_slots);
    p->busy_count = 0u;
    p->peak_busy = 0u;
    p->next_hint = (total_slots > 1u) ? 1u : 0u;
}

static inline uint32_t enuma_ufs_slot_busy_count(const struct enuma_ufs_slot_pool *p)
{
    return p ? p->busy_count : 0u;
}

/* Permanently retire a slot whose hardware completion timed out or faulted. */
static inline bool enuma_ufs_slot_quarantine(struct enuma_ufs_slot_pool *p, uint32_t slot, bool is_write)
{
    if (!p || slot == 0u || slot >= p->total_slots) return false;
    uint32_t bit = (1u << slot);
    if ((p->valid_mask & bit) == 0u) return false;
    p->valid_mask &= ~bit;
    p->free_mask &= ~bit;
    p->quarantined_mask |= bit;
    if (p->busy_count > 0u) --p->busy_count;
    if (is_write && p->write_inflight > 0u) --p->write_inflight;
    return true;
}

/* Non-blocking slot acquire respecting write fairness cap. Returns 0 on failure, else slot 1..31. */
static inline uint32_t enuma_ufs_slot_try_take(struct enuma_ufs_slot_pool *p, bool is_write)
{
    if (!p || p->free_mask == 0u || p->total_slots <= 1u) return 0u;
    if (is_write && p->write_inflight >= p->write_cap) return 0u;

    uint32_t start = p->next_hint;
    if (start < 1u || start >= p->total_slots) start = 1u;
    for (uint32_t i = 0u; i < p->pool_slots; ++i) {
        uint32_t s = start + i;
        if (s >= p->total_slots) s = 1u + (s - p->total_slots);
        uint32_t bit = (1u << s);
        if (p->free_mask & bit) {
            p->free_mask &= ~bit;
            ++p->busy_count;
            if (p->busy_count > p->peak_busy) p->peak_busy = p->busy_count;
            if (is_write) ++p->write_inflight;
            p->next_hint = (s + 1u < p->total_slots) ? (s + 1u) : 1u;
            return s;
        }
    }
    return 0u;
}

static inline bool enuma_ufs_slot_free(struct enuma_ufs_slot_pool *p, uint32_t slot, bool is_write)
{
    if (!p || slot == 0u || slot >= p->total_slots) return false;
    uint32_t bit = (1u << slot);
    if ((p->valid_mask & bit) == 0u || (p->free_mask & bit) != 0u) return false;
    p->free_mask |= bit;
    if (p->busy_count > 0u) --p->busy_count;
    if (is_write && p->write_inflight > 0u) --p->write_inflight;
    return true;
}

static inline bool enuma_ufs_scsi_should_retry(uint8_t scsi_status, uint32_t attempt, uint32_t max_retries)
{
    return attempt < max_retries &&
           (scsi_status == ENUMA_UFS_SCSI_BUSY || scsi_status == ENUMA_UFS_SCSI_TASK_FULL);
}

static inline uint32_t enuma_ufs_irq_done_mask(uint32_t outstanding, uint32_t dbr)
{
    return outstanding & ~dbr;
}

static inline uint64_t enuma_ufs_adaptive_spin_ticks(uint64_t base_ticks, uint32_t busy_slots)
{
    return (busy_slots >= ENUMA_UFS_WAIT_QD_SLEEP) ? 0u : base_ticks;
}

static inline uint32_t enuma_ufs_sync_busy_count(uint32_t outstanding, uint32_t async_submitted)
{
    uint32_t x = outstanding & ~async_submitted;
    uint32_t c = 0u;
    while (x) {
        x &= (x - 1u);
        ++c;
    }
    return c;
}

static inline bool enuma_ufs_should_wake_sync(uint32_t sync_wait_mask, uint32_t slot)
{
    if (slot >= ENUMA_UFS_MAX_SLOTS) return false;
    return (sync_wait_mask & (1u << slot)) != 0u;
}

/* Acquire up to `want` read slots in a single lock acquisition. Returns count acquired. */
static inline uint32_t enuma_ufs_slot_try_take_batch(struct enuma_ufs_slot_pool *p,
                                                     uint32_t want,
                                                     uint32_t *out_slots)
{
    if (!p || !out_slots || want == 0u) return 0u;
    uint32_t got = 0u;
    while (got < want) {
        uint32_t s = enuma_ufs_slot_try_take(p, false);
        if (!s) break;
        out_slots[got++] = s;
    }
    return got;
}

/* Release a batch of slots in a single lock acquisition. */
static inline void enuma_ufs_slot_free_batch(struct enuma_ufs_slot_pool *p,
                                             const uint32_t *slots,
                                             uint32_t count,
                                             bool is_write)
{
    if (!p || !slots) return;
    for (uint32_t i = 0u; i < count; ++i) {
        if (slots[i]) (void)enuma_ufs_slot_free(p, slots[i], is_write);
    }
}

static inline enum enuma_ufs_wait_step enuma_ufs_wait_decide(
    enum enuma_ufs_wait_mode mode,
    bool irq_mode,
    bool can_block,
    bool preempt_pending,
    uint64_t elapsed_ticks,
    uint64_t eff_spin_ticks)
{
    if (!irq_mode || !can_block) {
        return ENUMA_UFS_WAIT_PAUSE;
    }
    if (mode == ENUMA_UFS_WAIT_MODE_SLEEP) {
        return ENUMA_UFS_WAIT_SLEEP;
    }
    if (mode == ENUMA_UFS_WAIT_MODE_SPIN) {
        return ENUMA_UFS_WAIT_SPIN;
    }
    if (preempt_pending || elapsed_ticks >= eff_spin_ticks) {
        return ENUMA_UFS_WAIT_SLEEP;
    }
    return ENUMA_UFS_WAIT_SPIN;
}

/* Validate UFSHCI UTRD OCS + Response UPIU header, residual, and SCSI sense. */
static inline bool enuma_ufs_validate_response(
    uint32_t ocs,
    const uint8_t *rsp,
    uint32_t rsp_len,
    uint8_t expected_type,
    uint8_t expected_lun,
    uint8_t expected_tag,
    struct enuma_ufs_rsp_info *out)
{
    struct enuma_ufs_rsp_info tmp;
    tmp.ocs = ocs;
    tmp.upiu_type = 0u;
    tmp.response = 0u;
    tmp.flags = 0u;
    tmp.lun = 0u;
    tmp.task_tag = 0u;
    tmp.scsi_status = 0u;
    tmp.residual = 0u;
    tmp.sense_key = 0u;
    tmp.asc = 0u;
    tmp.ascq = 0u;
    tmp.has_sense = false;
    tmp.ok = false;

    if (!rsp || rsp_len < 32u || (ocs & 0xffu) != 0u) {
        if (out) *out = tmp;
        return false;
    }

    tmp.upiu_type   = rsp[0];
    tmp.flags       = rsp[1];
    tmp.lun         = rsp[2];
    tmp.task_tag    = rsp[3];
    tmp.response    = rsp[6];
    tmp.scsi_status = rsp[7];
    tmp.residual = ((uint32_t)rsp[12] << 24) | ((uint32_t)rsp[13] << 16) |
                   ((uint32_t)rsp[14] << 8)  |  (uint32_t)rsp[15];

    if (tmp.upiu_type != expected_type ||
        tmp.lun != expected_lun ||
        tmp.task_tag != expected_tag ||
        tmp.response != 0u) {
        if (out) *out = tmp;
        return false;
    }

    if (rsp_len >= 34u) {
        uint32_t seg_len = ((uint32_t)rsp[10] << 8) | (uint32_t)rsp[11];
        if (seg_len >= 2u && 32u + seg_len <= rsp_len) {
            uint32_t sense_len = ((uint32_t)rsp[32] << 8) | (uint32_t)rsp[33];
            const uint8_t *sd = rsp + 34;
            if (sense_len >= 14u && 34u + sense_len <= rsp_len) {
                uint8_t fmt = sd[0] & 0x7fu;
                if (fmt == 0x70u || fmt == 0x71u) {
                    tmp.has_sense = true;
                    tmp.sense_key = sd[2] & 0x0fu;
                    tmp.asc = sd[12];
                    tmp.ascq = sd[13];
                } else if (fmt == 0x72u || fmt == 0x73u) {
                    tmp.has_sense = true;
                    tmp.sense_key = sd[1] & 0x0fu;
                    tmp.asc = sd[2];
                    tmp.ascq = sd[3];
                }
            }
        }
    }

    if ((tmp.flags & (ENUMA_UFS_RSP_UNDERFLOW | ENUMA_UFS_RSP_OVERFLOW)) != 0u ||
        tmp.residual != 0u ||
        tmp.scsi_status != ENUMA_UFS_SCSI_GOOD) {
        if (out) *out = tmp;
        return false;
    }

    tmp.ok = true;
    if (out) *out = tmp;
    return true;
}

/* ============================================================================
 * Wave 3 (#46): UFSHCI UTRIACR (0x4C) hardware interrupt aggregation & bench
 * ============================================================================ */
#define ENUMA_UFS_UTRIACR_IAEN      (1u << 31)
#define ENUMA_UFS_UTRIACR_IAPWEN    (1u << 24)
#define ENUMA_UFS_UTRIACR_IACT      (1u << 20)
#define ENUMA_UFS_UTRIACR_CTR       (1u << 16)
#define ENUMA_UFS_UTRIACR_IACTH_MAX 31u
#define ENUMA_UFS_UTRIACR_IATOV_MAX 255u
#define ENUMA_UFS_IA_LOW_QD_THRESH  4u

static inline uint32_t enuma_ufs_utriacr_cfg(uint32_t iacth, uint32_t iatoval)
{
    if (iacth == 0u) iacth = 1u;
    if (iacth > ENUMA_UFS_UTRIACR_IACTH_MAX) iacth = ENUMA_UFS_UTRIACR_IACTH_MAX;
    if (iatoval > ENUMA_UFS_UTRIACR_IATOV_MAX) iatoval = ENUMA_UFS_UTRIACR_IATOV_MAX;
    return ENUMA_UFS_UTRIACR_IAEN | ENUMA_UFS_UTRIACR_IAPWEN |
           ENUMA_UFS_UTRIACR_CTR | (iacth << 8) | iatoval;
}

static inline uint32_t enuma_ufs_utriacr_reset(void)
{
    /* Do NOT set IAPWEN when resetting counter/timer from ISR. */
    return ENUMA_UFS_UTRIACR_IAEN | ENUMA_UFS_UTRIACR_CTR;
}

/* Low-QD (busy < 4) or SYNC/FUA/admin sets UTRD DW0[24]=1 to bypass UTRIACR
 * for zero added latency; high-QD clears it so hardware coalesces SPI 297. */
static inline bool enuma_ufs_utrd_want_irq(uint32_t busy_slots, bool force_immediate)
{
    if (force_immediate) return true;
    return busy_slots < ENUMA_UFS_IA_LOW_QD_THRESH;
}

struct enuma_ufs_bench_result {
    uint32_t ok;
    uint32_t seq_mbps_x10;
    uint32_t seq_qd8_mbps_x10;
    uint32_t rand4k_qd1_iops;
    uint32_t rand4k_qd1_avg_us;
    uint32_t rand4k_qd16_iops;
    uint32_t rand4k_qd16_mbps_x10;
    uint32_t elapsed_ms;
};

/* ============================================================================
 * Wave 2 (#46): UFSHCI 3.0 DME_GET state machine & Query Read Flag validation
 * ============================================================================ */
#define ENUMA_UFS_REG_CAP               0x00u
#define ENUMA_UFS_REG_VER               0x08u
#define ENUMA_UFS_REG_IS                0x20u
#define ENUMA_UFS_REG_IE                0x24u
#define ENUMA_UFS_REG_HCS               0x30u /* Host Controller Status (UCRDY=bit3) */
#define ENUMA_UFS_REG_HCE               0x34u /* Host Controller Enable (HCE=bit0) */
#define ENUMA_UFS_REG_UTRIACR           0x4Cu
#define ENUMA_UFS_REG_UTRLBA            0x50u
#define ENUMA_UFS_REG_UTRLBAU           0x54u
#define ENUMA_UFS_REG_UTRLDBR           0x58u
#define ENUMA_UFS_REG_UTRLRSR           0x60u
#define ENUMA_UFS_REG_UICCMD            0x90u
#define ENUMA_UFS_REG_UICCMDARG1        0x94u
#define ENUMA_UFS_REG_UICCMDARG2        0x98u
#define ENUMA_UFS_REG_UICCMDARG3        0x9Cu

#define ENUMA_UFS_IS_UTRCS              (1u << 0)
#define ENUMA_UFS_IS_UCCS               (1u << 10)
#define ENUMA_UFS_HCS_DP                (1u << 0)
#define ENUMA_UFS_HCS_UTRLRDY           (1u << 1)
#define ENUMA_UFS_HCS_UTMRLRDY          (1u << 2)
#define ENUMA_UFS_HCS_UCRDY             (1u << 3)
#define ENUMA_UFS_UIC_DME_GET           0x01u

/* UniPro PA MIB attributes */
#define ENUMA_UFS_MIB_PA_ACTIVE_TX_LANES 0x1560u
#define ENUMA_UFS_MIB_PA_TX_GEAR         0x1568u
#define ENUMA_UFS_MIB_PA_HS_SERIES       0x156Au
#define ENUMA_UFS_MIB_PA_RX_GEAR         0x1583u

/* UFS 3.1 Query Request opcodes & Flag IDNs */
#define ENUMA_UFS_UPIU_QUERY_REQ         0x16u
#define ENUMA_UFS_QUERY_FUNC_STD_READ    0x01u
#define ENUMA_UFS_QUERY_OP_READ_FLAG     0x05u
#define ENUMA_UFS_FLAG_WRITE_BOOSTER_EN  0x0Eu

struct enuma_ufs_mmio_ops {
    uint32_t (*read32)(void *ctx, uint32_t reg);
    void     (*write32)(void *ctx, uint32_t reg, uint32_t val);
    void     (*barrier)(void *ctx);
    void     (*delay_us)(void *ctx, uint32_t us);
};

enum enuma_ufs_dme_status {
    ENUMA_UFS_DME_OK            = 0,
    ENUMA_UFS_DME_ERR_ARGS      = 1,
    ENUMA_UFS_DME_ERR_NOT_READY = 2, /* HCS.UCRDY (0x30 bit 3) never asserted */
    ENUMA_UFS_DME_ERR_TIMEOUT   = 3, /* IS.UCCS (0x20 bit 10) timed out */
    ENUMA_UFS_DME_ERR_RESULT    = 4, /* UICCMDARG2[7:0] != 0 */
};

/*
 * UFSHCI 3.0 §7.4.1 DME_GET sequence:
 *   1. Poll HCS (0x30) bit 3 (UCRDY) -- NEVER HCE (0x34).
 *   2. Clear stale IS.UCCS (0x20 bit 10).
 *   3. Write UICCMDARG1 = (attr << 16) | gen_sel_idx, ARG2 = 0, ARG3 = 0.
 *   4. Memory barrier, then write UICCMD (0x90) = 0x01 (DME_GET).
 *   5. Poll IS.UCCS (0x20 bit 10) until set.
 *   6. Read UICCMDARG2[7:0] (ConfigResultCode) and UICCMDARG3 (MIBvalue).
 *   7. W1C IS.UCCS (0x20 bit 10).
 */
static inline enum enuma_ufs_dme_status enuma_ufs_dme_get(
    const struct enuma_ufs_mmio_ops *ops,
    void *ctx,
    uint16_t attr,
    uint16_t gen_sel_idx,
    uint32_t ready_polls,
    uint32_t uccs_polls,
    uint32_t poll_delay_us,
    uint32_t *out_val,
    uint32_t *out_result_code)
{
    if (!ops || !ops->read32 || !ops->write32 || !out_val) {
        return ENUMA_UFS_DME_ERR_ARGS;
    }
    if (out_result_code) *out_result_code = 0u;

    uint32_t max_rdy = ready_polls ? ready_polls : 1u;
    bool ready = false;
    for (uint32_t i = 0u; i < max_rdy; ++i) {
        if ((ops->read32(ctx, ENUMA_UFS_REG_HCS) & ENUMA_UFS_HCS_UCRDY) != 0u) {
            ready = true;
            break;
        }
        if (ops->delay_us && i + 1u < max_rdy) ops->delay_us(ctx, poll_delay_us);
    }
    if (!ready) {
        return ENUMA_UFS_DME_ERR_NOT_READY;
    }

    ops->write32(ctx, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UCCS);
    ops->write32(ctx, ENUMA_UFS_REG_UICCMDARG1,
                 ((uint32_t)attr << 16) | (uint32_t)gen_sel_idx);
    ops->write32(ctx, ENUMA_UFS_REG_UICCMDARG2, 0u);
    ops->write32(ctx, ENUMA_UFS_REG_UICCMDARG3, 0u);
    if (ops->barrier) ops->barrier(ctx);
    ops->write32(ctx, ENUMA_UFS_REG_UICCMD, ENUMA_UFS_UIC_DME_GET);

    uint32_t max_uccs = uccs_polls ? uccs_polls : 1u;
    bool completed = false;
    for (uint32_t i = 0u; i < max_uccs; ++i) {
        if ((ops->read32(ctx, ENUMA_UFS_REG_IS) & ENUMA_UFS_IS_UCCS) != 0u) {
            completed = true;
            break;
        }
        if (ops->delay_us && i + 1u < max_uccs) ops->delay_us(ctx, poll_delay_us);
    }
    if (!completed) {
        return ENUMA_UFS_DME_ERR_TIMEOUT;
    }

    uint32_t res = ops->read32(ctx, ENUMA_UFS_REG_UICCMDARG2) & 0xffu;
    uint32_t val = ops->read32(ctx, ENUMA_UFS_REG_UICCMDARG3);
    ops->write32(ctx, ENUMA_UFS_REG_IS, ENUMA_UFS_IS_UCCS);
    if (out_result_code) *out_result_code = res;
    if (res != 0u) {
        return ENUMA_UFS_DME_ERR_RESULT;
    }
    *out_val = val;
    return ENUMA_UFS_DME_OK;
}

/* Non-poisoning validator for UFS Query Response UPIU (READ FLAG). */
static inline bool enuma_ufs_validate_query_flag_rsp(
    uint32_t ocs,
    const uint8_t *rsp,
    uint32_t rsp_len,
    uint8_t expected_tag,
    uint8_t expected_idn,
    uint32_t *out_flag_val)
{
    if (!rsp || rsp_len < 32u || !out_flag_val) return false;
    if ((ocs & 0xffu) != 0u) return false;
    if (rsp[0] != ENUMA_UFS_UPIU_QUERY_RSP) return false;
    if (rsp[3] != expected_tag) return false;
    if (rsp[6] != 0u) return false; /* Query Response != SUCCESS */
    if (rsp[12] != ENUMA_UFS_QUERY_OP_READ_FLAG || rsp[13] != expected_idn) return false;
    *out_flag_val = (uint32_t)(rsp[23] & 1u);
    return true;
}

/* ============================================================================
 * Wave 2 (#46): True non-blocking async slot lifecycle & OOO completion core
 * ============================================================================ */
enum enuma_ufs_async_slot_state {
    ENUMA_UFS_ASYNC_IDLE      = 0,
    ENUMA_UFS_ASYNC_SUBMITTED = 1,
};

typedef void (*enuma_ufs_async_complete_fn)(
    void *ctx,
    uint32_t slot,
    int status,
    uint64_t actual_bytes,
    bool quarantine);

struct enuma_ufs_async_slot {
    uint8_t  state;
    uint8_t  is_write;
    uint8_t  lun;
    uint8_t  dir;
    uint8_t  opcode;
    uint8_t  fua;
    uint8_t  retries;
    uint8_t  reserved;
    uint32_t blocks;
    uint32_t data_bytes;
    uint64_t lba;
    uint64_t deadline;
    void    *dma_buf;
    void    *req_ctx;
    enuma_ufs_async_complete_fn complete_fn;
};

struct enuma_ufs_async_tracker {
    struct enuma_ufs_async_slot slots[ENUMA_UFS_MAX_SLOTS];
    uint32_t submitted_mask;
    uint64_t async_submitted;
    uint64_t async_completed;
    uint64_t async_errors;
    uint32_t async_peak_inflight;
};

static inline void enuma_ufs_async_tracker_init(struct enuma_ufs_async_tracker *t)
{
    if (!t) return;
    t->submitted_mask = 0u;
    t->async_submitted = 0u;
    t->async_completed = 0u;
    t->async_errors = 0u;
    t->async_peak_inflight = 0u;
    for (uint32_t i = 0u; i < ENUMA_UFS_MAX_SLOTS; ++i) {
        t->slots[i].state = ENUMA_UFS_ASYNC_IDLE;
        t->slots[i].is_write = 0u;
        t->slots[i].lun = 0u;
        t->slots[i].dir = 0u;
        t->slots[i].opcode = 0u;
        t->slots[i].fua = 0u;
        t->slots[i].retries = 0u;
        t->slots[i].reserved = 0u;
        t->slots[i].blocks = 0u;
        t->slots[i].data_bytes = 0u;
        t->slots[i].lba = 0u;
        t->slots[i].deadline = 0u;
        t->slots[i].dma_buf = 0;
        t->slots[i].req_ctx = 0;
        t->slots[i].complete_fn = 0;
    }
}

static inline uint32_t enuma_ufs_popcount32(uint32_t v)
{
    uint32_t c = 0u;
    while (v) {
        v &= (v - 1u);
        ++c;
    }
    return c;
}

static inline bool enuma_ufs_async_submit(
    struct enuma_ufs_async_tracker *t,
    uint32_t slot,
    uint8_t lun,
    uint8_t dir,
    uint8_t opcode,
    bool is_write,
    bool fua,
    uint64_t lba,
    uint32_t blocks,
    uint32_t data_bytes,
    uint64_t deadline,
    void *dma_buf,
    void *req_ctx,
    enuma_ufs_async_complete_fn complete_fn)
{
    if (!t || slot == 0u || slot >= ENUMA_UFS_MAX_SLOTS || !complete_fn) return false;
    uint32_t bit = (1u << slot);
    if ((t->submitted_mask & bit) != 0u || t->slots[slot].state != ENUMA_UFS_ASYNC_IDLE) {
        return false;
    }
    struct enuma_ufs_async_slot *s = &t->slots[slot];
    s->state = ENUMA_UFS_ASYNC_SUBMITTED;
    s->is_write = is_write ? 1u : 0u;
    s->lun = lun;
    s->dir = dir;
    s->opcode = opcode;
    s->fua = fua ? 1u : 0u;
    s->retries = 0u;
    s->reserved = 0u;
    s->blocks = blocks;
    s->data_bytes = data_bytes;
    s->lba = lba;
    s->deadline = deadline;
    s->dma_buf = dma_buf;
    s->req_ctx = req_ctx;
    s->complete_fn = complete_fn;

    t->submitted_mask |= bit;
    ++t->async_submitted;
    uint32_t inflight = enuma_ufs_popcount32(t->submitted_mask);
    if (inflight > t->async_peak_inflight) {
        t->async_peak_inflight = inflight;
    }
    return true;
}

/*
 * Partition hardware-completed slots into async vs sync done masks.
 * Filters out pre-doorbell race bits whose UTRD OCS is still 0x0f (invalid/unwritten).
 */
static inline void enuma_ufs_async_isr_split(
    uint32_t outstanding,
    uint32_t dbr,
    uint32_t async_submitted,
    const uint32_t *slot_ocs,
    uint32_t *out_async_done,
    uint32_t *out_sync_done)
{
    uint32_t done = enuma_ufs_irq_done_mask(outstanding, dbr);
    uint32_t async_done = done & async_submitted;
    uint32_t sync_done = done & ~async_done;
    if (slot_ocs && async_done) {
        uint32_t m = async_done;
        while (m) {
            uint32_t s = 0u;
            while (((m >> s) & 1u) == 0u) ++s;
            m &= ~(1u << s);
            if ((slot_ocs[s] & 0xffu) == 0x0fu) {
                async_done &= ~(1u << s);
            }
        }
    }
    if (out_async_done) *out_async_done = async_done;
    if (out_sync_done) *out_sync_done = sync_done;
}

/*
 * Finalize an async slot and release (or quarantine) it back to `pool` BEFORE
 * handing the completion callback to the caller, guaranteeing that re-entrant
 * submissions inside IOStorage::complete never starve or double-own the slot.
 */
static inline bool enuma_ufs_async_finish_slot(
    struct enuma_ufs_async_tracker *t,
    struct enuma_ufs_slot_pool *pool,
    uint32_t slot,
    bool ok,
    bool quarantine,
    enuma_ufs_async_complete_fn *out_cb,
    void **out_ctx)
{
    if (!t || !pool || slot == 0u || slot >= ENUMA_UFS_MAX_SLOTS) return false;
    uint32_t bit = (1u << slot);
    if ((t->submitted_mask & bit) == 0u || t->slots[slot].state != ENUMA_UFS_ASYNC_SUBMITTED) {
        return false;
    }
    struct enuma_ufs_async_slot *s = &t->slots[slot];
    bool is_write = (s->is_write != 0u);
    enuma_ufs_async_complete_fn cb = s->complete_fn;
    void *ctx = s->req_ctx;

    s->state = ENUMA_UFS_ASYNC_IDLE;
    s->dma_buf = 0;
    s->req_ctx = 0;
    s->complete_fn = 0;
    t->submitted_mask &= ~bit;
    ++t->async_completed;
    if (!ok) ++t->async_errors;

    bool released = quarantine ? enuma_ufs_slot_quarantine(pool, slot, is_write)
                               : enuma_ufs_slot_free(pool, slot, is_write);
    if (!released) return false;

    if (out_cb) *out_cb = cb;
    if (out_ctx) *out_ctx = ctx;
    return true;
}

/* UniPro / UFSHCI 3.1 Gear4 & WriteBooster constants */
#define ENUMA_UFS_UIC_DME_GET               0x01u
#define ENUMA_UFS_UIC_DME_SET               0x02u
#define ENUMA_UFS_UIC_DME_PEER_GET          0x03u

#define ENUMA_UFS_MIB_PA_ACTIVE_TX_LANES    0x1560u
#define ENUMA_UFS_MIB_PA_CONNECTED_TX_LANES 0x1561u
#define ENUMA_UFS_MIB_PA_TX_TERMINATION     0x1569u
#define ENUMA_UFS_MIB_PA_PWRMODE            0x1571u
#define ENUMA_UFS_MIB_PA_ACTIVE_RX_LANES    0x1580u
#define ENUMA_UFS_MIB_PA_CONNECTED_RX_LANES 0x1581u
#define ENUMA_UFS_MIB_PA_RX_TERMINATION     0x1584u
#define ENUMA_UFS_MIB_PA_MAX_RX_HS_GEAR     0x1587u
#define ENUMA_UFS_MIB_PA_TX_HS_ADAPT_TYPE   0x15D4u
#define ENUMA_UFS_PA_INITIAL_ADAPT          0x01u

#define ENUMA_UFS_REG_HCS                   0x30u
#define ENUMA_UFS_HCS_UPMCRS_SHIFT          8u
#define ENUMA_UFS_HCS_UPMCRS_MASK           0x07u
#define ENUMA_UFS_PWR_LOCAL                 0x01u
#define ENUMA_UFS_IS_UPMS                   (1u << 4)
#define ENUMA_UFS_IS_UCCS                   (1u << 10)

#define ENUMA_UFS_EXT_FEAT_WB_BIT           (1u << 8)
#define ENUMA_UFS_WB_EXCEED_LIFETIME        0x0Au
#define ENUMA_UFS_FLAG_WB_FLUSH_EN          0x0Fu
#define ENUMA_UFS_FLAG_WB_FLUSH_HIBERN      0x10u
#define ENUMA_UFS_ATTR_WB_LIFETIME_EST      0x1Eu

struct enuma_ufs_wb_info {
    uint16_t spec_version;
    uint32_t ext_features;
    uint8_t  wb_supported;
    uint8_t  preserve_user_space;
    uint8_t  wb_type;        /* 0=dedicated LU, 1=shared */
    uint32_t shared_alloc_units;
    uint32_t lu_alloc_units;
    uint32_t lifetime_est;
};

static inline enum enuma_ufs_dme_status enuma_ufs_dme_cmd(
    const struct enuma_ufs_mmio_ops *ops,
    void *ctx,
    uint32_t opcode,
    uint16_t attr,
    uint16_t gen_selector,
    uint32_t set_val,
    uint32_t ucrdy_polls,
    uint32_t uccs_polls,
    uint32_t delay_us,
    uint32_t *out_val,
    uint32_t *out_res_code)
{
    if (!ops || !ops->read32 || !ops->write32) {
        return ENUMA_UFS_DME_ERR_TIMEOUT;
    }
    uint32_t ready = 0u;
    for (uint32_t i = 0u; i < ucrdy_polls; ++i) {
        if ((ops->read32(ctx, ENUMA_UFS_REG_HCS) & (1u << 3)) != 0u) {
            ready = 1u;
            break;
        }
        if (ops->delay_us && delay_us) ops->delay_us(ctx, delay_us);
    }
    if (!ready) return ENUMA_UFS_DME_ERR_NOT_READY;

    ops->write32(ctx, 0x20u, ENUMA_UFS_IS_UCCS);
    ops->write32(ctx, 0x94u, ((uint32_t)attr << 16) | (uint32_t)gen_selector);
    ops->write32(ctx, 0x98u, set_val);
    ops->write32(ctx, 0x9cu, 0u);
    if (ops->barrier) ops->barrier(ctx);
    ops->write32(ctx, 0x90u, opcode);
    if (ops->barrier) ops->barrier(ctx);

    uint32_t done = 0u;
    for (uint32_t i = 0u; i < uccs_polls; ++i) {
        if ((ops->read32(ctx, 0x20u) & ENUMA_UFS_IS_UCCS) != 0u) {
            done = 1u;
            break;
        }
        if (ops->delay_us && delay_us) ops->delay_us(ctx, delay_us);
    }
    if (!done) return ENUMA_UFS_DME_ERR_TIMEOUT;

    ops->write32(ctx, 0x20u, ENUMA_UFS_IS_UCCS);
    if (ops->barrier) ops->barrier(ctx);

    uint32_t rc = ops->read32(ctx, 0x98u) & 0xffu;
    if (out_res_code) *out_res_code = rc;
    if (rc != 0u) return ENUMA_UFS_DME_ERR_RESULT;

    if (out_val && opcode != ENUMA_UFS_UIC_DME_SET) {
        *out_val = ops->read32(ctx, 0x9cu);
    }
    return ENUMA_UFS_DME_OK;
}

/* Safe UniPro HS-Gear4 x2 Rate B power mode change (SM8250 hw_ver >= 4). Returns 0 on success. */
static inline int enuma_ufs_pmc_to_gear4(
    const struct enuma_ufs_mmio_ops *ops,
    void *ctx,
    uint32_t polls,
    uint32_t delay_us)
{
    if (!ops || !ops->read32 || !ops->write32) return -1;
    uint32_t loc_max = 0u, peer_max = 0u, tx_lanes = 0u, rx_lanes = 0u, rc = 0u;
    if (enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_GET, ENUMA_UFS_MIB_PA_MAX_RX_HS_GEAR, 0u, 0u, polls, polls, delay_us, &loc_max, &rc) != ENUMA_UFS_DME_OK || loc_max < 4u) {
        return -2;
    }
    if (enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_PEER_GET, ENUMA_UFS_MIB_PA_MAX_RX_HS_GEAR, 0u, 0u, polls, polls, delay_us, &peer_max, &rc) != ENUMA_UFS_DME_OK || peer_max < 4u) {
        return -3;
    }
    if (enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_GET, ENUMA_UFS_MIB_PA_CONNECTED_TX_LANES, 0u, 0u, polls, polls, delay_us, &tx_lanes, &rc) != ENUMA_UFS_DME_OK || tx_lanes != 2u ||
        enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_GET, ENUMA_UFS_MIB_PA_CONNECTED_RX_LANES, 0u, 0u, polls, polls, delay_us, &rx_lanes, &rc) != ENUMA_UFS_DME_OK || rx_lanes != 2u) {
        return -4;
    }
    const struct { uint16_t attr; uint32_t val; } kSeq[] = {
        { ENUMA_UFS_MIB_PA_TX_HS_ADAPT_TYPE, ENUMA_UFS_PA_INITIAL_ADAPT },
        { 0x1583u /* PA_RXGEAR */,           4u },
        { ENUMA_UFS_MIB_PA_ACTIVE_RX_LANES,  2u },
        { ENUMA_UFS_MIB_PA_RX_TERMINATION,   1u },
        { 0x1568u /* PA_TXGEAR */,           4u },
        { ENUMA_UFS_MIB_PA_ACTIVE_TX_LANES,  2u },
        { ENUMA_UFS_MIB_PA_TX_TERMINATION,   1u },
        { 0x156Au /* PA_HSSERIES */,         2u },
    };
    for (uint32_t i = 0u; i < sizeof(kSeq) / sizeof(kSeq[0]); ++i) {
        if (enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_SET, kSeq[i].attr, 0u, kSeq[i].val, polls, polls, delay_us, 0, &rc) != ENUMA_UFS_DME_OK) {
            return -5;
        }
    }
    ops->write32(ctx, 0x20u, ENUMA_UFS_IS_UPMS | ENUMA_UFS_IS_UCCS);
    if (ops->barrier) ops->barrier(ctx);
    if (enuma_ufs_dme_cmd(ops, ctx, ENUMA_UFS_UIC_DME_SET, ENUMA_UFS_MIB_PA_PWRMODE, 0u, 0x11u, polls, polls, delay_us, 0, &rc) != ENUMA_UFS_DME_OK) {
        return -6;
    }
    uint32_t upms = 0u;
    for (uint32_t i = 0u; i < polls; ++i) {
        if ((ops->read32(ctx, 0x20u) & ENUMA_UFS_IS_UPMS) != 0u) {
            upms = 1u;
            break;
        }
        if (ops->delay_us && delay_us) ops->delay_us(ctx, delay_us);
    }
    if (!upms) return -7;
    uint32_t upmcrs = (ops->read32(ctx, ENUMA_UFS_REG_HCS) >> ENUMA_UFS_HCS_UPMCRS_SHIFT) & ENUMA_UFS_HCS_UPMCRS_MASK;
    ops->write32(ctx, 0x20u, ENUMA_UFS_IS_UPMS | ENUMA_UFS_IS_UCCS);
    if (ops->barrier) ops->barrier(ctx);
    if (upmcrs != ENUMA_UFS_PWR_LOCAL) return -8;
    return 0;
}

static inline uint32_t enuma_ufs_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline bool enuma_ufs_parse_wb_device_desc(const uint8_t *desc, uint32_t len, struct enuma_ufs_wb_info *out)
{
    if (!desc || !out || len < 0x59u) return false;
    out->spec_version = (uint16_t)(((uint16_t)desc[0x10] << 8) | (uint16_t)desc[0x11]);
    out->ext_features = enuma_ufs_be32(desc + 0x4Fu);
    out->wb_supported = ((out->ext_features & ENUMA_UFS_EXT_FEAT_WB_BIT) != 0u &&
                         (out->spec_version >= 0x0310u || out->spec_version == 0x0220u)) ? 1u : 0u;
    out->preserve_user_space = desc[0x53];
    out->wb_type = desc[0x54];
    out->shared_alloc_units = enuma_ufs_be32(desc + 0x55u);
    return true;
}

static inline bool enuma_ufs_parse_wb_unit_desc(const uint8_t *desc, uint32_t len, struct enuma_ufs_wb_info *out)
{
    if (!desc || !out || len < 0x2Du) return false;
    out->lu_alloc_units = enuma_ufs_be32(desc + 0x29u);
    return true;
}

static inline bool enuma_ufs_wb_eligible(const struct enuma_ufs_wb_info *info)
{
    if (!info || !info->wb_supported) return false;
    uint32_t alloc_units = (info->wb_type == 1u) ? info->shared_alloc_units : info->lu_alloc_units;
    if (alloc_units == 0u) return false;
    if (info->lifetime_est == 0u || info->lifetime_est >= ENUMA_UFS_WB_EXCEED_LIFETIME) return false;
    return true;
}

/* Shared-READ / exclusive-WRITE page range conflict predicate (RamBlock direct I/O). */
static inline bool enuma_rb_range_conflicts(
    uint64_t a_first, uint64_t a_last, bool a_write,
    uint64_t b_first, uint64_t b_last, bool b_write)
{
    if (a_first > b_last || b_first > a_last) return false;
    return (a_write || b_write);
}

/* Compute earliest absolute deadline across submitted async slots (0 if none). */
static inline uint64_t enuma_ufs_async_earliest_deadline(const struct enuma_ufs_async_tracker *t)
{
    if (!t) return 0u;
    uint32_t m = t->submitted_mask;
    uint64_t earliest = 0u;
    while (m) {
        uint32_t s = 0u;
        while (((m >> s) & 1u) == 0u) ++s;
        m &= ~(1u << s);
        if (t->slots[s].state == ENUMA_UFS_ASYNC_SUBMITTED && t->slots[s].deadline != 0u) {
            if (earliest == 0u || t->slots[s].deadline < earliest) {
                earliest = t->slots[s].deadline;
            }
        }
    }
    return earliest;
}

/* Should submitter wake the async worker thread when doorbell transitions 0 -> non-0? */
static inline bool enuma_ufs_async_need_wake(uint32_t prev_submitted_mask)
{
    return prev_submitted_mask == 0u;
}

/* Compute WriteBooster 3-flag diag word: bits 0..2 = set OK, bits 4..6 = readback == 1. */
static inline uint32_t enuma_ufs_wb_flag_diag(
    bool set_en, bool set_fl, bool set_hib,
    uint32_t rb_en, uint32_t rb_fl, uint32_t rb_hib)
{
    uint32_t d = 0u;
    if (set_en)  d |= (1u << 0);
    if (set_fl)  d |= (1u << 1);
    if (set_hib) d |= (1u << 2);
    if (rb_en)   d |= (1u << 4);
    if (rb_fl)   d |= (1u << 5);
    if (rb_hib)  d |= (1u << 6);
    return d;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_UFS_QUEUE_CORE_H */
