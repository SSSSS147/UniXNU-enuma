/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "EnumaUfsQueueCore.h"

struct mock_map {
    uint64_t base_va;
    uint64_t pas[256];
    uint32_t count;
};

static uint64_t mock_vtophys(void *ctx, uint64_t va)
{
    const struct mock_map *m = (const struct mock_map *)ctx;
    if (va < m->base_va) return 0u;
    uint64_t idx = (va - m->base_va) / ENUMA_UFS_PAGE_BYTES;
    if (idx >= m->count) return 0u;
    return m->pas[idx];
}

static void test_prdt_packing(void)
{
    struct enuma_ufs_dma_limits lim = {
        .owned_base = 0x80000000ULL,
        .owned_end  = 0x200000000ULL,
        .dma_limit  = 0x1000000000ULL, /* 36-bit SMMU IDR2 */
    };
    uint32_t prdt[ENUMA_UFS_MAX_PRDS * 4u];
    struct mock_map m;
    memset(&m, 0, sizeof(m));
    m.base_va = 0xfffffff010000000ULL;

    /* Invalid alignments / zero / oversize */
    assert(enuma_ufs_build_prdt(m.base_va + 1u, 4096u, &lim, mock_vtophys, &m, prdt) == 0u);
    assert(enuma_ufs_build_prdt(m.base_va, 0u, &lim, mock_vtophys, &m, prdt) == 0u);
    assert(enuma_ufs_build_prdt(m.base_va, 4097u, &lim, mock_vtophys, &m, prdt) == 0u);
    assert(enuma_ufs_build_prdt(m.base_va, ENUMA_UFS_XFER_MAX_BYTES + 4096u, &lim, mock_vtophys, &m, prdt) == 0u);

    /* Contiguous 256 KiB -> 1 PRD */
    m.count = 64u;
    for (uint32_t i = 0u; i < 64u; ++i) m.pas[i] = 0x100000000ULL + (uint64_t)i * 4096u;
    memset(prdt, 0, sizeof(prdt));
    assert(enuma_ufs_build_prdt(m.base_va, 256u * 1024u, &lim, mock_vtophys, &m, prdt) == 1u);
    assert(prdt[0] == 0x00000000u && prdt[1] == 0x00000001u && prdt[3] == (256u * 1024u - 1u));

    /* Contiguous 260 KiB -> 2 PRDs (256 KiB + 4 KiB) */
    m.count = 65u;
    m.pas[64] = 0x100000000ULL + 64ULL * 4096u;
    assert(enuma_ufs_build_prdt(m.base_va, 260u * 1024u, &lim, mock_vtophys, &m, prdt) == 2u);
    assert(prdt[3] == (256u * 1024u - 1u));
    assert(prdt[7] == (4096u - 1u));

    /* Contiguous 768 KiB (max xfer cap) -> 3 PRDs (256 + 256 + 256 KiB) */
    m.count = 192u;
    for (uint32_t i = 0u; i < 192u; ++i) m.pas[i] = 0x120000000ULL + (uint64_t)i * 4096u;
    assert(enuma_ufs_build_prdt(m.base_va, 768u * 1024u, &lim, mock_vtophys, &m, prdt) == 3u);
    assert(ENUMA_UFS_XFER_MAX_BYTES == 768u * 1024u);

    /* 1 MiB exceeds 768 KiB worst-case 4 KiB PRDT cap -> rejected cleanly */
    m.count = 256u;
    for (uint32_t i = 0u; i < 256u; ++i) m.pas[i] = 0x120000000ULL + (uint64_t)i * 4096u;
    assert(enuma_ufs_build_prdt(m.base_va, 1024u * 1024u, &lim, mock_vtophys, &m, prdt) == 0u);

    /* Worst-case discontiguous 192 pages -> 192 PRDs (exact limit) */
    for (uint32_t i = 0u; i < 192u; ++i) m.pas[i] = 0x140000000ULL + (uint64_t)i * 8192u;
    assert(enuma_ufs_build_prdt(m.base_va, 192u * 4096u, &lim, mock_vtophys, &m, prdt) == 192u);
    uint64_t sum = 0u;
    for (uint32_t i = 0u; i < 192u; ++i) sum += (uint64_t)prdt[i * 4u + 3u] + 1u;
    assert(sum == 192u * 4096u);

    /* 193 discontiguous pages -> overflow rejected cleanly */
    m.pas[192] = 0x140000000ULL + 192ULL * 8192u;
    assert(enuma_ufs_build_prdt(m.base_va, 193u * 4096u, &lim, mock_vtophys, &m, prdt) == 0u);

    /* Out-of-owned / above dma_limit / unaligned / zero PA rejected */
    m.count = 4u;
    m.pas[0] = 0x70000000ULL;
    assert(enuma_ufs_build_prdt(m.base_va, 4096u, &lim, mock_vtophys, &m, prdt) == 0u);
    m.pas[0] = 0x1000000000ULL; /* >= dma_limit */
    assert(enuma_ufs_build_prdt(m.base_va, 4096u, &lim, mock_vtophys, &m, prdt) == 0u);
    m.pas[0] = 0x100000100ULL;
    assert(enuma_ufs_build_prdt(m.base_va, 4096u, &lim, mock_vtophys, &m, prdt) == 0u);
    m.pas[0] = 0ULL;
    assert(enuma_ufs_build_prdt(m.base_va, 4096u, &lim, mock_vtophys, &m, prdt) == 0u);

    printf("PASS test_prdt_packing\n");
}

static void test_slot_pool_fairness(void)
{
    struct enuma_ufs_slot_pool pool;
    enuma_ufs_slot_pool_init(&pool, 32u);
    assert(pool.pool_slots == 31u);
    assert(pool.write_cap == 15u);
    assert((pool.valid_mask & 1u) == 0u);
    assert(pool.quarantined_mask == 0u);

    uint32_t wslots[32];
    for (uint32_t i = 0u; i < 15u; ++i) {
        uint32_t s = enuma_ufs_slot_try_take(&pool, true);
        assert(s >= 1u && s <= 31u);
        wslots[i] = s;
    }
    assert(enuma_ufs_slot_try_take(&pool, true) == 0u);

    uint32_t rslots[32];
    for (uint32_t i = 0u; i < 16u; ++i) {
        uint32_t s = enuma_ufs_slot_try_take(&pool, false);
        assert(s >= 1u && s <= 31u);
        rslots[i] = s;
    }
    assert(enuma_ufs_slot_try_take(&pool, false) == 0u);
    assert(pool.peak_busy == 31u);
    assert(enuma_ufs_slot_busy_count(&pool) == 31u);

    assert(!enuma_ufs_slot_free(&pool, 0u, false));
    assert(enuma_ufs_slot_free(&pool, wslots[0], true));
    assert(!enuma_ufs_slot_free(&pool, wslots[0], true));

    for (uint32_t i = 1u; i < 15u; ++i) assert(enuma_ufs_slot_free(&pool, wslots[i], true));
    for (uint32_t i = 0u; i < 16u; ++i) assert(enuma_ufs_slot_free(&pool, rslots[i], false));
    assert(pool.busy_count == 0u);
    assert(pool.write_inflight == 0u);
    assert(pool.free_mask == pool.valid_mask);

    printf("PASS test_slot_pool_fairness\n");
}

static void test_slot_quarantine(void)
{
    struct enuma_ufs_slot_pool pool;
    enuma_ufs_slot_pool_init(&pool, 32u);

    uint32_t q = enuma_ufs_slot_try_take(&pool, true);
    assert(q >= 1u && q <= 31u);
    assert(pool.busy_count == 1u && pool.write_inflight == 1u);

    /* Quarantine timed-out slot: must never be freed or reallocated. */
    assert(enuma_ufs_slot_quarantine(&pool, q, true));
    assert(!enuma_ufs_slot_quarantine(&pool, q, true)); /* idempotent reject */
    assert(!enuma_ufs_slot_quarantine(&pool, 0u, false));
    assert(!enuma_ufs_slot_free(&pool, q, true));
    assert(pool.busy_count == 0u && pool.write_inflight == 0u);
    assert((pool.quarantined_mask & (1u << q)) != 0u);
    assert((pool.valid_mask & (1u << q)) == 0u);

    uint32_t taken[32];
    uint32_t n = 0u;
    for (;;) {
        uint32_t s = enuma_ufs_slot_try_take(&pool, false);
        if (!s) break;
        assert(s != q);
        taken[n++] = s;
    }
    assert(n == 30u);
    for (uint32_t i = 0u; i < n; ++i) assert(enuma_ufs_slot_free(&pool, taken[i], false));

    printf("PASS test_slot_quarantine\n");
}

static void test_wait_decide(void)
{
    assert(enuma_ufs_adaptive_spin_ticks(200u, 1u) == 200u);
    assert(enuma_ufs_adaptive_spin_ticks(200u, 15u) == 200u);
    assert(enuma_ufs_adaptive_spin_ticks(200u, 16u) == 0u);
    assert(enuma_ufs_adaptive_spin_ticks(200u, 31u) == 0u);
    /* Async submitted slots must not eat sync r4k1 spin budget */
    assert(enuma_ufs_sync_busy_count(0x00000FFFu, 0x00000FFEu) == 1u);
    assert(enuma_ufs_should_wake_sync(0x00000010u, 4u) == true);
    assert(enuma_ufs_should_wake_sync(0x00000010u, 3u) == false);

    /* !irq_mode or !can_block always yields PAUSE */
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, false, true, false, 0u, 200u) == ENUMA_UFS_WAIT_PAUSE);
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, true, false, false, 0u, 200u) == ENUMA_UFS_WAIT_PAUSE);
    /* Explicit modes */
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_SLEEP, true, true, false, 0u, 200u) == ENUMA_UFS_WAIT_SLEEP);
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_SPIN, true, true, true, 999u, 0u) == ENUMA_UFS_WAIT_SPIN);
    /* Paced mode transitions */
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, true, true, false, 50u, 200u) == ENUMA_UFS_WAIT_SPIN);
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, true, true, true, 50u, 200u) == ENUMA_UFS_WAIT_SLEEP);
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, true, true, false, 200u, 200u) == ENUMA_UFS_WAIT_SLEEP);
    assert(enuma_ufs_wait_decide(ENUMA_UFS_WAIT_MODE_PACED, true, true, false, 0u, 0u) == ENUMA_UFS_WAIT_SLEEP);

    printf("PASS test_wait_decide\n");
}

static void test_irq_done_mask_and_ooo(void)
{
    uint32_t outstanding = (1u << 1) | (1u << 4) | (1u << 7) | (1u << 15);
    /* Early ISR while all still in DBR -> 0 done */
    assert(enuma_ufs_irq_done_mask(outstanding, outstanding) == 0u);
    /* Out-of-order completion of slots 7 and 15 */
    uint32_t dbr = (1u << 1) | (1u << 4);
    assert(enuma_ufs_irq_done_mask(outstanding, dbr) == ((1u << 7) | (1u << 15)));
    /* Unrelated slot 0 cleared in DBR must not report in outstanding mask */
    assert(enuma_ufs_irq_done_mask(outstanding, dbr | (1u << 2)) == ((1u << 7) | (1u << 15)));
    /* All completed */
    assert(enuma_ufs_irq_done_mask(outstanding, 0u) == outstanding);

    printf("PASS test_irq_done_mask_and_ooo\n");
}

static void test_validate_response(void)
{
    uint8_t rsp[64];
    struct enuma_ufs_rsp_info info;

    /* Healthy command response */
    memset(rsp, 0, sizeof(rsp));
    rsp[0] = ENUMA_UFS_UPIU_CMD_RSP;
    rsp[2] = 0u; /* LUN 0 */
    rsp[3] = 5u; /* tag 5 */
    assert(enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    assert(info.ok && info.scsi_status == 0u && !info.has_sense);

    /* Bad OCS */
    assert(!enuma_ufs_validate_response(0x0fu, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    /* Wrong tag / LUN / UPIU type */
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 6u, &info));
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 1u, 5u, &info));
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_QUERY_RSP, 0u, 5u, &info));

    /* Underflow / nonzero residual */
    rsp[1] = ENUMA_UFS_RSP_UNDERFLOW;
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    rsp[1] = 0u;
    rsp[15] = 16u;
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    rsp[15] = 0u;

    /* CHECK CONDITION with fixed sense (0x70) */
    rsp[7] = ENUMA_UFS_SCSI_CHECK_COND;
    rsp[10] = 0u; rsp[11] = 20u; /* data segment len = 20 */
    rsp[32] = 0u; rsp[33] = 18u; /* sense len = 18 */
    rsp[34] = 0x70u; rsp[36] = 0x05u; rsp[46] = 0x21u; rsp[47] = 0x00u;
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    assert(info.has_sense && info.sense_key == 0x05u && info.asc == 0x21u && info.ascq == 0x00u);

    /* Descriptor sense (0x72) */
    memset(rsp + 34, 0, 20);
    rsp[34] = 0x72u; rsp[35] = 0x03u; rsp[36] = 0x11u; rsp[37] = 0x04u;
    assert(!enuma_ufs_validate_response(0u, rsp, sizeof(rsp), ENUMA_UFS_UPIU_CMD_RSP, 0u, 5u, &info));
    assert(info.has_sense && info.sense_key == 0x03u && info.asc == 0x11u && info.ascq == 0x04u);

    printf("PASS test_validate_response\n");
}

static void test_scsi_retry(void)
{
    assert(enuma_ufs_scsi_should_retry(ENUMA_UFS_SCSI_BUSY, 0u, 50u));
    assert(enuma_ufs_scsi_should_retry(ENUMA_UFS_SCSI_TASK_FULL, 49u, 50u));
    assert(!enuma_ufs_scsi_should_retry(ENUMA_UFS_SCSI_BUSY, 50u, 50u));
    assert(!enuma_ufs_scsi_should_retry(ENUMA_UFS_SCSI_CHECK_COND, 0u, 50u));
    printf("PASS test_scsi_retry\n");
}

static void test_utriacr_and_irq_bypass(void)
{
    uint32_t cfg = enuma_ufs_utriacr_cfg(6u, 2u);
    assert(cfg == 0x81010602u);
    assert((cfg & ENUMA_UFS_UTRIACR_IAEN) != 0u);
    assert((cfg & ENUMA_UFS_UTRIACR_IAPWEN) != 0u);
    assert((cfg & ENUMA_UFS_UTRIACR_CTR) != 0u);
    assert(((cfg >> 8) & 0x1Fu) == 6u);
    assert((cfg & 0xFFu) == 2u);

    /* Clamping bounds */
    uint32_t clamped = enuma_ufs_utriacr_cfg(99u, 999u);
    assert(((clamped >> 8) & 0x1Fu) == 31u);
    assert((clamped & 0xFFu) == 255u);
    uint32_t mincfg = enuma_ufs_utriacr_cfg(0u, 0u);
    assert(((mincfg >> 8) & 0x1Fu) == 1u);

    /* Reset must NOT set IAPWEN */
    uint32_t rst = enuma_ufs_utriacr_reset();
    assert(rst == 0x80010000u);
    assert((rst & ENUMA_UFS_UTRIACR_IAPWEN) == 0u);

    /* Low-QD / SYNC / FUA bypass; high-QD coalesces */
    assert(enuma_ufs_utrd_want_irq(0u, false) == true);
    assert(enuma_ufs_utrd_want_irq(3u, false) == true);
    assert(enuma_ufs_utrd_want_irq(4u, false) == false);
    assert(enuma_ufs_utrd_want_irq(16u, false) == false);
    assert(enuma_ufs_utrd_want_irq(16u, true) == true);

    printf("PASS test_utriacr_and_irq_bypass\n");
}

struct mock_dme_hw {
    uint32_t hcs;
    uint32_t hce;
    uint32_t is_reg;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
    uint32_t uiccmd;
    uint32_t ready_after;
    uint32_t hcs_reads;
    uint32_t hce_reads;
    uint32_t uccs_after;
    uint32_t is_reads_after_cmd;
    uint32_t barriers;
    uint32_t delays;
    uint32_t reply_res;
    uint32_t reply_val;
    bool     cmd_issued;
    bool     cleared_stale_uccs_before_cmd;
    bool     cleared_uccs_after_cmd;
};

static uint32_t mock_dme_read32(void *ctx, uint32_t reg)
{
    struct mock_dme_hw *hw = (struct mock_dme_hw *)ctx;
    switch (reg) {
    case ENUMA_UFS_REG_HCS:
        ++hw->hcs_reads;
        if (hw->hcs_reads >= hw->ready_after) {
            hw->hcs |= ENUMA_UFS_HCS_UCRDY;
        }
        return hw->hcs;
    case ENUMA_UFS_REG_HCE:
        ++hw->hce_reads;
        return hw->hce;
    case ENUMA_UFS_REG_IS:
        if (hw->cmd_issued) {
            ++hw->is_reads_after_cmd;
            if (hw->uccs_after != 0u && hw->is_reads_after_cmd >= hw->uccs_after) {
                hw->is_reg |= ENUMA_UFS_IS_UCCS;
                hw->arg2 = hw->reply_res;
                hw->arg3 = hw->reply_val;
            }
        }
        return hw->is_reg;
    case ENUMA_UFS_REG_UICCMDARG1: return hw->arg1;
    case ENUMA_UFS_REG_UICCMDARG2: return hw->arg2;
    case ENUMA_UFS_REG_UICCMDARG3: return hw->arg3;
    default: return 0u;
    }
}

static void mock_dme_write32(void *ctx, uint32_t reg, uint32_t val)
{
    struct mock_dme_hw *hw = (struct mock_dme_hw *)ctx;
    switch (reg) {
    case ENUMA_UFS_REG_IS:
        if (val & ENUMA_UFS_IS_UCCS) {
            hw->is_reg &= ~ENUMA_UFS_IS_UCCS;
            if (!hw->cmd_issued) hw->cleared_stale_uccs_before_cmd = true;
            else hw->cleared_uccs_after_cmd = true;
        }
        break;
    case ENUMA_UFS_REG_UICCMDARG1: hw->arg1 = val; break;
    case ENUMA_UFS_REG_UICCMDARG2: hw->arg2 = val; break;
    case ENUMA_UFS_REG_UICCMDARG3: hw->arg3 = val; break;
    case ENUMA_UFS_REG_UICCMD:
        assert(hw->cleared_stale_uccs_before_cmd);
        assert(hw->barriers > 0u);
        assert((hw->is_reg & ENUMA_UFS_IS_UCCS) == 0u);
        hw->uiccmd = val;
        hw->cmd_issued = true;
        break;
    default: break;
    }
}

static void mock_dme_barrier(void *ctx)
{
    struct mock_dme_hw *hw = (struct mock_dme_hw *)ctx;
    ++hw->barriers;
}

static void mock_dme_delay(void *ctx, uint32_t us)
{
    struct mock_dme_hw *hw = (struct mock_dme_hw *)ctx;
    (void)us;
    ++hw->delays;
}

static void test_dme_get_and_query_flag(void)
{
    const struct enuma_ufs_mmio_ops ops = {
        mock_dme_read32,
        mock_dme_write32,
        mock_dme_barrier,
        mock_dme_delay,
    };

    /* Verify HCS (0x30) is polled, HCE (0x34) is NEVER read, stale IS.UCCS cleared before cmd */
    struct mock_dme_hw hw;
    memset(&hw, 0, sizeof(hw));
    hw.hce = 1u; /* HCE bit 0 set, bit 3 clear -- old bug read 0x34 and always failed! */
    hw.is_reg = ENUMA_UFS_IS_UCCS; /* stale UCCS set before command */
    hw.ready_after = 3u;           /* HCS.UCRDY asserts on 3rd poll */
    hw.uccs_after = 2u;            /* IS.UCCS asserts on 2nd poll after UICCMD */
    hw.reply_res = 0u;
    hw.reply_val = 4u;             /* HS-G4 */

    uint32_t val = 0u, res = 99u;
    assert(enuma_ufs_dme_get(&ops, &hw, ENUMA_UFS_MIB_PA_TX_GEAR, 0u, 10u, 10u, 10u, &val, &res) ==
           ENUMA_UFS_DME_OK);
    assert(val == 4u && res == 0u);
    assert(hw.hce_reads == 0u);
    assert(hw.hcs_reads == 3u);
    assert(hw.arg1 == ((uint32_t)ENUMA_UFS_MIB_PA_TX_GEAR << 16));
    assert(hw.uiccmd == ENUMA_UFS_UIC_DME_GET);
    assert(hw.cleared_stale_uccs_before_cmd);
    assert(hw.cleared_uccs_after_cmd);
    assert((hw.is_reg & ENUMA_UFS_IS_UCCS) == 0u);

    /* Non-zero ConfigResultCode returns ERR_RESULT and still clears IS.UCCS */
    memset(&hw, 0, sizeof(hw));
    hw.ready_after = 1u;
    hw.uccs_after = 1u;
    hw.reply_res = 0x01u; /* INVALID_MIB_ATTRIBUTE */
    hw.reply_val = 0xdeadbeefu;
    val = 0x1234u;
    assert(enuma_ufs_dme_get(&ops, &hw, ENUMA_UFS_MIB_PA_RX_GEAR, 0u, 5u, 5u, 10u, &val, &res) ==
           ENUMA_UFS_DME_ERR_RESULT);
    assert(res == 0x01u && val == 0x1234u && hw.cleared_uccs_after_cmd);

    /* HCS.UCRDY timeout -> ERR_NOT_READY without issuing UICCMD */
    memset(&hw, 0, sizeof(hw));
    hw.ready_after = 99u;
    assert(enuma_ufs_dme_get(&ops, &hw, ENUMA_UFS_MIB_PA_HS_SERIES, 0u, 4u, 5u, 10u, &val, &res) ==
           ENUMA_UFS_DME_ERR_NOT_READY);
    assert(!hw.cmd_issued && hw.hce_reads == 0u);

    /* IS.UCCS timeout -> ERR_TIMEOUT */
    memset(&hw, 0, sizeof(hw));
    hw.ready_after = 1u;
    hw.uccs_after = 0u; /* never completes */
    assert(enuma_ufs_dme_get(&ops, &hw, ENUMA_UFS_MIB_PA_ACTIVE_TX_LANES, 0u, 4u, 5u, 10u, &val, &res) ==
           ENUMA_UFS_DME_ERR_TIMEOUT);
    assert(hw.cmd_issued);

    /* UFS 3.1 Query Read Flag (fWriteBoosterEn = 0x0E) validator */
    uint8_t qrsp[64];
    memset(qrsp, 0, sizeof(qrsp));
    qrsp[0] = ENUMA_UFS_UPIU_QUERY_RSP;
    qrsp[3] = 1u;
    qrsp[6] = 0u; /* SUCCESS */
    qrsp[12] = ENUMA_UFS_QUERY_OP_READ_FLAG;
    qrsp[13] = ENUMA_UFS_FLAG_WRITE_BOOSTER_EN;
    qrsp[23] = 1u;
    uint32_t wb = 0u;
    assert(enuma_ufs_validate_query_flag_rsp(0u, qrsp, sizeof(qrsp), 1u, ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &wb));
    assert(wb == 1u);
    qrsp[23] = 0u;
    assert(enuma_ufs_validate_query_flag_rsp(0u, qrsp, sizeof(qrsp), 1u, ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &wb));
    assert(wb == 0u);
    /* Unsupported flag (Query Response 0xF9) rejected cleanly */
    qrsp[6] = 0xf9u;
    assert(!enuma_ufs_validate_query_flag_rsp(0u, qrsp, sizeof(qrsp), 1u, ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &wb));
    qrsp[6] = 0u;
    assert(!enuma_ufs_validate_query_flag_rsp(0x0fu, qrsp, sizeof(qrsp), 1u, ENUMA_UFS_FLAG_WRITE_BOOSTER_EN, &wb));

    printf("PASS test_dme_get_and_query_flag\n");
}

struct mock_async_req {
    uint32_t id;
    int      buf_ref;
    int      dev_ref;
    int      completed;
    int      status;
    uint64_t actual_bytes;
    bool     reenter_submit;
    struct enuma_ufs_slot_pool *pool;
    struct enuma_ufs_async_tracker *tracker;
    uint32_t reentered_slot;
};

static uint32_t g_mock_complete_order[16];
static uint32_t g_mock_complete_count = 0u;

static void mock_async_complete_cb(void *ctx, uint32_t slot, int status,
                                   uint64_t actual_bytes, bool quarantine)
{
    struct mock_async_req *r = (struct mock_async_req *)ctx;
    /* Invariant: slot MUST already be released (or quarantined) in pool BEFORE callback runs! */
    uint32_t bit = (1u << slot);
    if (quarantine) {
        assert((r->pool->quarantined_mask & bit) != 0u);
        assert((r->pool->valid_mask & bit) == 0u);
    } else {
        assert((r->pool->free_mask & bit) != 0u);
    }
    assert((r->tracker->submitted_mask & bit) == 0u);

    r->completed += 1;
    r->status = status;
    r->actual_bytes = actual_bytes;
    g_mock_complete_order[g_mock_complete_count++] = r->id;

    /* Simulate IOStorage::complete -> buffer->release() & self->release() */
    r->buf_ref -= 1;
    r->dev_ref -= 1;
    assert(r->buf_ref == 0 && r->dev_ref == 0);

    /* Test re-entrant submission directly from inside IOStorage::complete callback */
    if (r->reenter_submit) {
        uint32_t ns = enuma_ufs_slot_try_take(r->pool, false);
        assert(ns >= 1u && ns <= 31u);
        r->reentered_slot = ns;
    }
}

static void test_async_ooo_completion_and_invariants(void)
{
    struct enuma_ufs_slot_pool pool;
    struct enuma_ufs_async_tracker tracker;
    enuma_ufs_slot_pool_init(&pool, 32u);
    enuma_ufs_async_tracker_init(&tracker);
    g_mock_complete_count = 0u;

    /* Submit 4 async reads + 2 async writes + 1 concurrent sync slot */
    struct mock_async_req reqs[6];
    uint32_t slots[6];
    uint32_t outstanding = 0u;
    for (uint32_t i = 0u; i < 6u; ++i) {
        bool is_w = (i >= 4u);
        slots[i] = enuma_ufs_slot_try_take(&pool, is_w);
        assert(slots[i] >= 1u && slots[i] <= 31u);
        memset(&reqs[i], 0, sizeof(reqs[i]));
        reqs[i].id = i + 1u;
        reqs[i].buf_ref = 1;
        reqs[i].dev_ref = 1;
        reqs[i].pool = &pool;
        reqs[i].tracker = &tracker;
        reqs[i].reenter_submit = (i == 2u); /* req #3 re-enters pool inside callback */
        assert(enuma_ufs_async_submit(&tracker, slots[i], 0u,
                                      is_w ? ENUMA_UFS_DIR_WRITE : ENUMA_UFS_DIR_READ,
                                      is_w ? 0x2Au : 0x28u, is_w, is_w,
                                      100u + i, 2u, 8192u, 1000u,
                                      (void *)(uintptr_t)(0x10000u + i * 4096u),
                                      &reqs[i], mock_async_complete_cb));
        outstanding |= (1u << slots[i]);
    }
    /* Duplicate submit on an active slot must fail */
    assert(!enuma_ufs_async_submit(&tracker, slots[0], 0u, ENUMA_UFS_DIR_READ, 0x28u,
                                   false, false, 0u, 1u, 4096u, 1000u, 0, &reqs[0],
                                   mock_async_complete_cb));
    assert(tracker.async_submitted == 6u);
    assert(tracker.async_peak_inflight == 6u);

    /* Concurrent sync slot */
    uint32_t sync_slot = enuma_ufs_slot_try_take(&pool, false);
    assert(sync_slot >= 1u && sync_slot <= 31u);
    outstanding |= (1u << sync_slot);

    /* Simulate ISR: OOO completion of reqs[4] (write), reqs[2] (read), sync_slot,
     * PLUS pre-doorbell race on reqs[5] (bit clear in DBR but OCS still 0x0f!). */
    uint32_t slot_ocs[ENUMA_UFS_MAX_SLOTS];
    for (uint32_t i = 0u; i < ENUMA_UFS_MAX_SLOTS; ++i) slot_ocs[i] = 0x0fu;
    slot_ocs[slots[4]] = 0x00u;
    slot_ocs[slots[2]] = 0x00u;
    slot_ocs[sync_slot] = 0x00u;
    /* slots[5] intentionally left at 0x0f to verify pre-doorbell guard */
    uint32_t dbr = outstanding & ~((1u << slots[4]) | (1u << slots[2]) | (1u << slots[5]) | (1u << sync_slot));
    uint32_t async_done = 0u, sync_done = 0u;
    enuma_ufs_async_isr_split(outstanding, dbr, tracker.submitted_mask, slot_ocs, &async_done, &sync_done);
    assert(async_done == ((1u << slots[4]) | (1u << slots[2])));
    assert(sync_done == (1u << sync_slot));
    outstanding &= ~(async_done | sync_done);
    assert(enuma_ufs_slot_free(&pool, sync_slot, false));

    /* Drain reqs[4] and reqs[2] out of order */
    uint32_t ooo_first[2] = { slots[4], slots[2] };
    for (uint32_t k = 0u; k < 2u; ++k) {
        enuma_ufs_async_complete_fn cb = 0;
        void *ctx = 0;
        assert(enuma_ufs_async_finish_slot(&tracker, &pool, ooo_first[k], true, false, &cb, &ctx));
        assert(cb != 0 && ctx != 0);
        cb(ctx, ooo_first[k], 0, 8192u, false);
    }
    /* Double finish on already-completed slot must fail */
    assert(!enuma_ufs_async_finish_slot(&tracker, &pool, slots[4], true, false, 0, 0));
    /* Re-entrant submit inside reqs[2] callback succeeded; free it now */
    assert(reqs[2].reentered_slot >= 1u && reqs[2].reentered_slot <= 31u);
    assert(enuma_ufs_slot_free(&pool, reqs[2].reentered_slot, false));

    /* Complete remaining slots: reqs[0] ok, reqs[1] error+quarantine, reqs[3] ok, reqs[5] ok */
    uint32_t rest[4] = { slots[5], slots[1], slots[3], slots[0] };
    for (uint32_t k = 0u; k < 4u; ++k) {
        bool is_err = (rest[k] == slots[1]);
        enuma_ufs_async_complete_fn cb = 0;
        void *ctx = 0;
        assert(enuma_ufs_async_finish_slot(&tracker, &pool, rest[k], !is_err, is_err, &cb, &ctx));
        cb(ctx, rest[k], is_err ? -1 : 0, is_err ? 0u : 8192u, is_err);
    }

    assert(g_mock_complete_count == 6u);
    assert(g_mock_complete_order[0] == 5u && g_mock_complete_order[1] == 3u &&
           g_mock_complete_order[2] == 6u && g_mock_complete_order[3] == 2u &&
           g_mock_complete_order[4] == 4u && g_mock_complete_order[5] == 1u);
    assert(tracker.submitted_mask == 0u);
    assert(tracker.async_completed == 6u);
    assert(tracker.async_errors == 1u);
    assert(pool.busy_count == 0u && pool.write_inflight == 0u);
    assert(pool.quarantined_mask == (1u << slots[1]));
    for (uint32_t i = 0u; i < 6u; ++i) {
        assert(reqs[i].completed == 1 && reqs[i].buf_ref == 0 && reqs[i].dev_ref == 0);
        if (i == 1u) assert(reqs[i].status == -1 && reqs[i].actual_bytes == 0u);
        else assert(reqs[i].status == 0 && reqs[i].actual_bytes == 8192u);
    }

    printf("PASS test_async_ooo_completion_and_invariants\n");
}

static void test_slot_pool_batch_take_free(void)
{
    struct enuma_ufs_slot_pool pool;
    enuma_ufs_slot_pool_init(&pool, 32u);
    uint32_t batch[8] = {0};
    assert(enuma_ufs_slot_try_take_batch(&pool, 8u, batch) == 8u);
    assert(pool.busy_count == 8u);
    enuma_ufs_slot_free_batch(&pool, batch, 8u, false);
    assert(pool.busy_count == 0u);
    printf("PASS test_slot_pool_batch_take_free\n");
}

static void test_wb_descriptor_eligibility(void)
{
    uint8_t dev[0x59];
    uint8_t unit[0x2D];
    memset(dev, 0, sizeof(dev));
    memset(unit, 0, sizeof(unit));
    dev[0x10] = 0x03u; dev[0x11] = 0x10u; /* UFS 3.1 */
    dev[0x4F] = 0x00u; dev[0x50] = 0x00u; dev[0x51] = 0x01u; dev[0x52] = 0x00u; /* BIT(8) */
    dev[0x53] = 0x01u; /* preserve user space */
    dev[0x54] = 0x00u; /* dedicated LU */
    unit[0x29] = 0x00u; unit[0x2A] = 0x00u; unit[0x2B] = 0x04u; unit[0x2C] = 0x00u; /* 1024 alloc units */

    struct enuma_ufs_wb_info info;
    memset(&info, 0, sizeof(info));
    assert(enuma_ufs_parse_wb_device_desc(dev, sizeof(dev), &info));
    assert(enuma_ufs_parse_wb_unit_desc(unit, sizeof(unit), &info));
    info.lifetime_est = 0x02u; /* 10-20% */
    assert(enuma_ufs_wb_eligible(&info) == true);
    info.lifetime_est = 0x0Au; /* >=90% fuse */
    assert(enuma_ufs_wb_eligible(&info) == false);
    info.lifetime_est = 0x01u;
    dev[0x51] = 0x00u; /* WB unsupported */
    assert(enuma_ufs_parse_wb_device_desc(dev, sizeof(dev), &info));
    assert(enuma_ufs_wb_eligible(&info) == false);
    printf("PASS test_wb_descriptor_eligibility\n");
}

static void test_wave1_range_locks_and_wb_flags(void)
{
    /* Shared reads coexist on overlapping ranges */
    assert(!enuma_rb_range_conflicts(10u, 20u, false, 15u, 25u, false));
    /* Read vs write conflicts on overlap, not on disjoint */
    assert(enuma_rb_range_conflicts(10u, 20u, false, 20u, 25u, true));
    assert(enuma_rb_range_conflicts(10u, 20u, true, 10u, 10u, false));
    assert(!enuma_rb_range_conflicts(10u, 20u, false, 21u, 30u, true));
    /* Write vs write conflicts on overlap */
    assert(enuma_rb_range_conflicts(10u, 20u, true, 15u, 16u, true));
    assert(!enuma_rb_range_conflicts(10u, 20u, true, 21u, 30u, true));

    /* Empty-queue 0 -> non-0 wakeup rule */
    assert(enuma_ufs_async_need_wake(0u) == true);
    assert(enuma_ufs_async_need_wake(1u << 3) == false);

    /* Earliest deadline scan across active async slots */
    struct enuma_ufs_async_tracker t;
    enuma_ufs_async_tracker_init(&t);
    assert(enuma_ufs_async_earliest_deadline(&t) == 0u);
    assert(enuma_ufs_async_submit(&t, 2u, 0u, ENUMA_UFS_DIR_READ, 0x28u, false, false, 0u, 1u, 4096u, 5000u, 0, 0, mock_async_complete_cb));
    assert(enuma_ufs_async_submit(&t, 5u, 0u, ENUMA_UFS_DIR_READ, 0x28u, false, false, 1u, 1u, 4096u, 3000u, 0, 0, mock_async_complete_cb));
    assert(enuma_ufs_async_submit(&t, 7u, 0u, ENUMA_UFS_DIR_READ, 0x28u, false, false, 2u, 1u, 4096u, 4000u, 0, 0, mock_async_complete_cb));
    assert(enuma_ufs_async_earliest_deadline(&t) == 3000u);

    /* Independent WriteBooster 3-flag diag encoding */
    assert(enuma_ufs_wb_flag_diag(true, true, true, 1u, 1u, 1u) == 0x77u);
    assert(enuma_ufs_wb_flag_diag(true, true, false, 1u, 0u, 1u) == 0x53u);
    assert(enuma_ufs_wb_flag_diag(false, false, false, 0u, 0u, 0u) == 0x00u);

    printf("PASS test_wave1_range_locks_and_wb_flags\n");
}

int main(void)
{
    test_prdt_packing();
    test_slot_pool_fairness();
    test_slot_quarantine();
    test_wait_decide();
    test_irq_done_mask_and_ooo();
    test_validate_response();
    test_scsi_retry();
    test_utriacr_and_irq_bypass();
    test_dme_get_and_query_flag();
    test_async_ooo_completion_and_invariants();
    test_slot_pool_batch_take_free();
    test_wb_descriptor_eligibility();
    test_wave1_range_locks_and_wb_flags();
    printf("ALL UFS QUEUE TESTS PASS\n");
    return 0;
}
