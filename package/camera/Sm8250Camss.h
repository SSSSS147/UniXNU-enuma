// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 (kona) Camera Subsystem (CamSS) HAL: CCI I2C, CSIPHY v1.2.1 (D-PHY / C-PHY),
// CSID-lite 480, and IFE-lite 480 RDI RAW10 4-frame ring buffer DMA for enuma.
// Base addresses and CCI timings verified against .cache/firmware/fdt-live.dts.
#ifndef ENUMA_SM8250_CAMSS_H
#define ENUMA_SM8250_CAMSS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verified physical base addresses from .cache/firmware/fdt-live.dts.
#define SM8250_CAMCC_PHYS               0x0AD00000ULL
#define SM8250_CCI0_PHYS                0x0AC4F000ULL   // qcom,cci@ac4f000 (SPI 0x1cc)
#define SM8250_CCI1_PHYS                0x0AC50000ULL   // qcom,cci@ac50000 (SPI 0x10f)
#define SM8250_CCI_SIZE                 0x00001000ULL

#define SM8250_CSIPHY0_PHYS             0x0AC6A000ULL   // qcom,csiphy@ac6a000 (Rear Depth)
#define SM8250_CSIPHY1_PHYS             0x0AC6C000ULL   // qcom,csiphy@ac6c000 (Rear Main)
#define SM8250_CSIPHY4_PHYS             0x0AC72000ULL   // qcom,csiphy@ac72000 (Front)
#define SM8250_CSIPHY_SIZE              0x00002000ULL

#define SM8250_IFE_LITE0_PHYS           0x0ACD9000ULL   // qcom,ife-lite0@acd9000 (SPI 0x1d5)
#define SM8250_IFE_LITE0_SIZE           0x00002200ULL
#define SM8250_CSID_LITE0_PHYS          0x0ACD9200ULL   // qcom,csid-lite0@acd9200 (SPI 0x1d4)
#define SM8250_CSID_LITE0_SIZE          0x00001000ULL
#define SM8250_IFE_LITE1_PHYS           0x0ACDB200ULL   // qcom,ife-lite1@acdb200 (SPI 0x168)
#define SM8250_CSID_LITE1_PHYS          0x0ACDB400ULL   // qcom,csid-lite1@acdb400 (SPI 0x167)

// Error codes (negative POSIX-style, freestanding).
#define CAMSS_OK                        0
#define CAMSS_ERR_INVAL                 (-22)
#define CAMSS_ERR_IO                    (-5)
#define CAMSS_ERR_NACK                  (-6)
#define CAMSS_ERR_TIMEOUT               (-110)
#define CAMSS_ERR_BUSY                  (-16)
#define CAMSS_ERR_AGAIN                 (-11)
#define CAMSS_ERR_STATE                 (-77)

// Generic MMIO callback interface for freestanding / host-mock execution.
struct sm8250_mmio_ops {
    void *ctx;
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, unsigned us);
};

// ============================================================================
// 1. SM8250 CCI (Camera Control Interface) I2C Master
// ============================================================================
#define SM8250_CCI_BUS_COUNT            2u
#define SM8250_CCI_MASTER_COUNT         2u
#define SM8250_CCI_CLK_SRC_HZ           37500000u       // 0x23c3460 from fdt-live.dts

// CCI top-level registers (verified against SM8250 i2c-qcom-cci & T970Camera.cpp).
#define CCI_HW_VERSION                  0x0000u
#define CCI_RESET_CMD                   0x0004u
#define CCI_QUEUE_START                 0x0008u
#define CCI_HALT_REQ                    0x0034u

// Per-master I2C timing & control registers (master m in {0, 1}).
#define CCI_I2C_M_SCL_CTL(m)            (0x0100u + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_SDA_CTL_0(m)          (0x0104u + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_SDA_CTL_1(m)          (0x0108u + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_SDA_CTL_2(m)          (0x010Cu + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_MISC_CTL(m)           (0x0110u + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_READ_DATA(m)          (0x0118u + ((uint32_t)(m) * 0x0100u))
#define CCI_I2C_M_READ_BUF_LEVEL(m)     (0x011Cu + ((uint32_t)(m) * 0x0100u))

// Per-master Queue q command FIFO registers (q in {0, 1}).
#define CCI_I2C_M_Q_EXEC_WORD_CNT(m, q) (0x0300u + ((uint32_t)(m) * 0x0200u) + ((uint32_t)(q) * 0x0100u))
#define CCI_I2C_M_Q_CUR_WORD_CNT(m, q)  (0x0304u + ((uint32_t)(m) * 0x0200u) + ((uint32_t)(q) * 0x0100u))
#define CCI_I2C_M_Q_LOAD_DATA(m, q)     (0x0310u + ((uint32_t)(m) * 0x0200u) + ((uint32_t)(q) * 0x0100u))
#define CCI_I2C_M_Q0_LOAD_DATA(m)       CCI_I2C_M_Q_LOAD_DATA(m, 0u)
#define CCI_I2C_M_Q0_EXEC_WORD_CNT(m)   CCI_I2C_M_Q_EXEC_WORD_CNT(m, 0u)
#define CCI_I2C_M_Q0_CUR_WORD_CNT(m)    CCI_I2C_M_Q_CUR_WORD_CNT(m, 0u)

// CCI IRQ registers.
#define CCI_IRQ_GLOBAL_CLEAR_CMD        0x0C00u
#define CCI_IRQ_MASK_0                  0x0C04u
#define CCI_IRQ_CLEAR_0                 0x0C08u
#define CCI_IRQ_STATUS_0                0x0C0Cu

// CCI IRQ status bits (SM8250 i2c-qcom-cci).
#define CCI_IRQ_STATUS_0_RST_DONE       (1u << 24)
#define CCI_IRQ_STATUS_0_I2C_M0_RD_DONE (1u << 0)
#define CCI_IRQ_STATUS_0_I2C_M0_Q0_DONE (1u << 4)
#define CCI_IRQ_STATUS_0_I2C_M0_Q1_DONE (1u << 8)
#define CCI_IRQ_STATUS_0_I2C_M1_RD_DONE (1u << 12)
#define CCI_IRQ_STATUS_0_I2C_M1_Q0_DONE (1u << 16)
#define CCI_IRQ_STATUS_0_I2C_M1_Q1_DONE (1u << 20)
#define CCI_IRQ_STATUS_0_I2C_M0_ERROR   0x18000EE6u
#define CCI_IRQ_STATUS_0_I2C_M1_ERROR   0x60EE6000u
#define CCI_IRQ_STATUS_0_I2C_M0_NACK    ((1u << 27) | (1u << 28))
#define CCI_IRQ_STATUS_0_I2C_M1_NACK    ((1u << 29) | (1u << 30))

// CCI reset command & queue start masks.
#define CCI_RESET_CMD_RMSK              0x0F73F3F7u
#define CCI_QUEUE_START_M0_Q0           (1u << 0)
#define CCI_QUEUE_START_M0_Q1           (1u << 1)
#define CCI_QUEUE_START_M1_Q0           (1u << 2)
#define CCI_QUEUE_START_M1_Q1           (1u << 3)

// CCI queue command opcodes (bits [3:0], SM8250 i2c-qcom-cci v1.7).
#define CCI_CMD_SET_I2C_ADDR            1u
#define CCI_CMD_WAIT                    2u
#define CCI_CMD_REPORT                  8u
#define CCI_CMD_I2C_WRITE               9u
#define CCI_CMD_I2C_READ                10u

enum sm8250_cci_freq {
    SM8250_CCI_FREQ_100KHZ = 0,
    SM8250_CCI_FREQ_400KHZ = 1,
    SM8250_CCI_FREQ_1000KHZ = 2,
};

enum sm8250_cci_addr_width {
    SM8250_CCI_ADDR_8BIT = 1,
    SM8250_CCI_ADDR_16BIT = 2,
};

enum sm8250_cci_data_width {
    SM8250_CCI_DATA_8BIT = 1,
    SM8250_CCI_DATA_16BIT = 2,
};

struct sm8250_cci_reg_op {
    uint16_t reg;
    uint16_t val;
    uint16_t delay_us;
};

struct sm8250_cci_timing {
    uint16_t thigh;
    uint16_t tlow;
    uint16_t tsu_sto;
    uint16_t tsu_sta;
    uint16_t thd_dat;
    uint16_t thd_sta;
    uint16_t tbuf;
    uint8_t scl_stretch_en;
    uint8_t trdhld;
    uint8_t tsp;
};

struct sm8250_cci {
    struct sm8250_mmio_ops io;
    uint8_t bus_id;         // 0 = cci0 (0xac4f000), 1 = cci1 (0xac50000)
    uint32_t hw_version;
    unsigned poll_limit;
    bool initialized;
};

const struct sm8250_cci_timing *sm8250_cci_get_timing(enum sm8250_cci_freq freq);
int sm8250_cci_init(struct sm8250_cci *cci, uint8_t bus_id, const struct sm8250_mmio_ops *io);
int sm8250_cci_configure_master(struct sm8250_cci *cci, uint8_t master, enum sm8250_cci_freq freq);
int sm8250_cci_write_reg(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                         enum sm8250_cci_addr_width addr_w, uint16_t reg,
                         enum sm8250_cci_data_width data_w, uint16_t val);
int sm8250_cci_read_reg(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                        enum sm8250_cci_addr_width addr_w, uint16_t reg,
                        enum sm8250_cci_data_width data_w, uint16_t *out_val);
int sm8250_cci_write_table(struct sm8250_cci *cci, uint8_t master, uint8_t slave_addr7,
                           enum sm8250_cci_addr_width addr_w,
                           enum sm8250_cci_data_width data_w,
                           const struct sm8250_cci_reg_op *table, size_t count);

// ============================================================================
// 2. SM8250 CSIPHY v1.2.1 (3ph-1-0 gen2 D-PHY & C-PHY 3-phase)
//    Verified against Linux camss-csiphy-3ph-1-0.c & T970Camera.cpp.
// ============================================================================
#define CSIPHY_HW_VERSION               0x0000u
#define CSIPHY_LANE_STRIDE              0x0200u
#define CSIPHY_LN_CFG0(l)               (((uint32_t)(l) * CSIPHY_LANE_STRIDE) + 0x0000u)
#define CSIPHY_LN_CFG1(l)               (((uint32_t)(l) * CSIPHY_LANE_STRIDE) + 0x0004u)
#define CSIPHY_LN_SETTLE_CNT(l)         (((uint32_t)(l) * CSIPHY_LANE_STRIDE) + 0x0008u)
#define CSIPHY_LN_CFG2(l)               (((uint32_t)(l) * CSIPHY_LANE_STRIDE) + 0x000Cu)
#define CSIPHY_LN_CPHY_CFG(l)           (((uint32_t)(l) * CSIPHY_LANE_STRIDE) + 0x0030u)
#define CSIPHY_CLK_LN_BASE              0x0700u
#define CSIPHY_LN_AUX_BASE(l)           (0x0900u + ((uint32_t)(l) * 0x0100u))
#define CSIPHY_CLK_LN_AUX_BASE          0x0C80u

#define CSIPHY_COMMON_CTRL0             0x0800u
#define CSIPHY_COMMON_STATUS0           0x0804u
#define CSIPHY_COMMON_LANE_EN           0x0814u   // CTRL5: clock lane (0x80) | BIT(2*pos)
#define CSIPHY_COMMON_PWRDN_B           0x0818u   // CTRL6
#define CSIPHY_COMMON_MODE_CFG          0x081Cu   // CTRL7
#define CSIPHY_COMMON_IRQ_MASK          0x082Cu   // IRQ_MASK0 (n=11..21)
#define CSIPHY_COMMON_IRQ_CLEAR         0x086Cu
#define CSIPHY_COMMON_CFG_DONE          0x0884u

#define CSIPHY_CTRL0_SW_RESET           (1u << 0)
#define CSIPHY_CTRL0_ENABLE             (1u << 1)
#define CSIPHY_CTRL0_CPHY_ENABLE        0x0Eu
#define CSIPHY_MODE_DPHY                0x02u
#define CSIPHY_MODE_CPHY_3PHASE         0x52u
#define CSIPHY_LN_CPHY_3PHASE_EN        (1u << 0)

enum sm8250_csiphy_mode {
    SM8250_CSIPHY_DPHY = 0,
    SM8250_CSIPHY_CPHY_3PHASE = 1,
};

struct sm8250_csiphy_cfg {
    enum sm8250_csiphy_mode mode;
    uint8_t num_lanes;          // D-PHY: 1..4 data lanes; C-PHY: 1..3 trios
    uint32_t link_freq_mhz;     // Per-lane bit rate (D-PHY) or symbol rate (C-PHY) in MHz
    uint8_t lane_mask;          // Bitmask of active lanes (0 = auto-compute from num_lanes)
};

struct sm8250_csiphy {
    struct sm8250_mmio_ops io;
    uint8_t phy_id;             // 0, 1, or 4 on enuma
    enum sm8250_csiphy_mode mode;
    uint8_t active_lane_mask;
    uint8_t settle_cnt;
    bool streaming;
};

uint8_t sm8250_csiphy_calc_settle_cnt(uint32_t link_freq_mhz, enum sm8250_csiphy_mode mode);
int sm8250_csiphy_init(struct sm8250_csiphy *phy, uint8_t phy_id,
                       const struct sm8250_mmio_ops *io,
                       const struct sm8250_csiphy_cfg *cfg);
int sm8250_csiphy_deinit(struct sm8250_csiphy *phy);

// ============================================================================
// 3. SM8250 CSID-lite 480 + IFE-lite 480 RDI RAW10 4-Frame Ring Buffer
// ============================================================================
#define SM8250_CAMSS_RING_FRAMES        4u
#define SM8250_CAMSS_DMA_ALIGN          16u
#define MIPI_CSI2_DT_RAW10              0x2Bu

// CSID-lite 480 registers (base 0x0ACD9200; verified against cam_ife_csid_lite480.h & T970Camera.cpp).
#define CSID_HW_VERSION                 0x0000u
#define CSID_RST_STROBES                0x0010u
#define CSID_CSI2_RX_IRQ_STATUS         0x0020u
#define CSID_CSI2_RX_IRQ_MASK           0x0024u
#define CSID_CSI2_RX_IRQ_CLEAR          0x0028u
#define CSID_RDI0_IRQ_STATUS            0x0030u
#define CSID_RDI0_IRQ_MASK              0x0034u
#define CSID_RDI0_IRQ_CLEAR             0x0038u
#define CSID_TOP_IRQ_STATUS             0x0070u
#define CSID_TOP_IRQ_MASK               0x0074u
#define CSID_TOP_IRQ_CLEAR              0x0078u
#define CSID_IRQ_CMD                    0x0080u
#define CSID_CSI2_RX_CFG0               0x0100u
#define CSID_CSI2_RX_CFG1               0x0104u
#define CSID_CSI2_RX_CAPTURE_CTRL       0x0108u
#define CSID_CSI2_RX_CAPTURED_SHORT     0x0128u
#define CSID_CSI2_RX_CAPTURED_LONG      0x0130u
#define CSID_CSI2_RX_TOTAL_PKTS         0x0160u
#define CSID_CSI2_RX_ECC_STATS          0x0164u
#define CSID_CSI2_RX_CRC_ERRS           0x0168u
#define CSID_RDI0_CFG0                  0x0200u
#define CSID_RDI0_CFG1                  0x0204u
#define CSID_RDI0_CTRL                  0x0208u
#define CSID_RDI0_FRM_DROP_PATTERN      0x020Cu
#define CSID_RDI0_FRM_DROP_PERIOD       0x0210u
#define CSID_RDI0_IRQ_SUBSPL_PATTERN    0x0214u
#define CSID_RDI0_IRQ_SUBSPL_PERIOD     0x0218u
#define CSID_RDI0_RPP_VCROP             0x0220u

#define CSID_RST_STROBES_SW_RST         0x1Eu
#define CSID_TOP_IRQ_RST_DONE           (1u << 0)
#define CSID_RDI0_CTRL_HALT_IMMEDIATE   0x00u
#define CSID_RDI0_CTRL_RESUME_AT_FRAME  0x01u

// IFE-lite 480 RDI Write Master 0 registers (base 0x0ACD9000; verified against camss-vfe-480.c & T970Camera.cpp).
#define IFE_LITE_HW_VERSION             0x0000u
#define IFE_LITE_GLOBAL_RESET_CMD       0x000Cu
#define IFE_LITE_REG_UPDATE_CMD         0x0020u
#define IFE_LITE_TOP_IRQ_CMD            0x0024u
#define IFE_LITE_TOP_IRQ_MASK           0x0028u
#define IFE_LITE_TOP_IRQ_CLEAR          0x0034u
#define IFE_LITE_TOP_IRQ_STATUS         0x0040u
#define IFE_LITE_BUS_BASE               0x1A00u
#define IFE_LITE_BUS_CGC_OVRD           (IFE_LITE_BUS_BASE + 0x0008u)
#define IFE_LITE_BUS_WR_IRQ_MASK0       (IFE_LITE_BUS_BASE + 0x0018u)
#define IFE_LITE_BUS_WR_IRQ_CLEAR0      (IFE_LITE_BUS_BASE + 0x0020u)
#define IFE_LITE_BUS_WR_IRQ_STATUS0     (IFE_LITE_BUS_BASE + 0x0028u)
#define IFE_LITE_BUS_WR_IRQ_CMD         (IFE_LITE_BUS_BASE + 0x0030u)
#define IFE_LITE_WM0_BASE               (IFE_LITE_BUS_BASE + 0x0200u)
#define IFE_LITE_WM0_CFG                (IFE_LITE_WM0_BASE + 0x0000u)
#define IFE_LITE_WM0_IMAGE_ADDR         (IFE_LITE_WM0_BASE + 0x0004u)
#define IFE_LITE_WM0_FRAME_INCR         (IFE_LITE_WM0_BASE + 0x0008u)
#define IFE_LITE_WM0_IMAGE_CFG_0        (IFE_LITE_WM0_BASE + 0x000Cu)
#define IFE_LITE_WM0_IMAGE_CFG_2        (IFE_LITE_WM0_BASE + 0x0014u)
#define IFE_LITE_WM0_PACKER_CFG         (IFE_LITE_WM0_BASE + 0x0018u)
#define IFE_LITE_WM0_IRQ_SUBSPL_PERIOD  (IFE_LITE_WM0_BASE + 0x0030u)
#define IFE_LITE_WM0_IRQ_SUBSPL_PATTERN (IFE_LITE_WM0_BASE + 0x0034u)
#define IFE_LITE_WM0_FRMDROP_PERIOD     (IFE_LITE_WM0_BASE + 0x0038u)
#define IFE_LITE_WM0_FRMDROP_PATTERN    (IFE_LITE_WM0_BASE + 0x003Cu)
#define IFE_LITE_WM0_BURST_LIMIT        (IFE_LITE_WM0_BASE + 0x0064u)
#define IFE_LITE_WM0_REG_UPDATE         IFE_LITE_REG_UPDATE_CMD

#define IFE_LITE_TOP_IRQ_RST_ACK        (1u << 17)
#define IFE_LITE_TOP_IRQ_BUS            (1u << 4)
#define IFE_LITE_IRQ_RUP_DONE           (1u << 0)
#define IFE_LITE_IRQ_WM0_FRAME_DONE     (1u << 4)
#define IFE_LITE_IRQ_WM0_OVERFLOW       (1u << 5)
#define IFE_LITE_WM0_CFG_EN             ((1u << 0) | (1u << 16))  // enable + MIPI raw mode
#define IFE_LITE_WM0_PACKER_RAW10       0x00u                     // pass-through MIPI packed RAW10

enum sm8250_rdi_buf_state {
    SM8250_RDI_BUF_FREE = 0,
    SM8250_RDI_BUF_QUEUED = 1,
    SM8250_RDI_BUF_READY = 2,
    SM8250_RDI_BUF_IN_USE = 3,
};

struct sm8250_rdi_frame {
    uint64_t iova;
    uint32_t size_bytes;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t sequence;
    uint64_t timestamp_ns;
    uint8_t slot_index;
    enum sm8250_rdi_buf_state state;
};

struct sm8250_rdi_format {
    uint32_t width;
    uint32_t height;
    uint8_t mipi_dt;        // MIPI_CSI2_DT_RAW10 (0x2B)
    uint8_t vc;             // Virtual channel (0..3)
    uint8_t phy_sel;        // CSIPHY index (0, 1, 4)
    uint8_t num_lanes;
    enum sm8250_csiphy_mode phy_mode;
};

struct sm8250_camss_rdi_pipe {
    struct sm8250_mmio_ops csid_io;
    struct sm8250_mmio_ops ife_io;
    struct sm8250_rdi_format fmt;
    struct sm8250_rdi_frame ring[SM8250_CAMSS_RING_FRAMES];
    uint8_t active_slot;
    uint8_t ready_head;
    uint8_t ready_count;
    uint32_t frame_seq;
    uint32_t dropped_frames;
    uint32_t overflow_count;
    unsigned poll_limit;
    bool ring_bound;
    bool streaming;
};

// Computes 64-byte-aligned RAW10 line stride (10 bits/pixel packed: ceil(width*5/4) aligned to 64).
uint32_t sm8250_raw10_stride_bytes(uint32_t width);

// Computes minimum frame buffer size in bytes for RAW10 capture.
uint32_t sm8250_raw10_frame_bytes(uint32_t width, uint32_t height);

// Initializes CSID-lite0 + IFE-lite0 pipeline structures.
int sm8250_rdi_pipe_init(struct sm8250_camss_rdi_pipe *pipe,
                         const struct sm8250_mmio_ops *csid_io,
                         const struct sm8250_mmio_ops *ife_io);

// Binds 4 pre-allocated DMA IOVAs to the RDI 4-frame ring buffer.
int sm8250_rdi_ring_bind(struct sm8250_camss_rdi_pipe *pipe,
                         const struct sm8250_rdi_format *fmt,
                         const uint64_t iovas[SM8250_CAMSS_RING_FRAMES],
                         uint32_t buf_size_bytes);

// Resets & programs CSID-lite0 + IFE-lite0 WM0 and starts RDI RAW10 capture.
int sm8250_rdi_pipe_start(struct sm8250_camss_rdi_pipe *pipe);

// Halts CSID-lite0 + IFE-lite0 WM0 RDI capture.
int sm8250_rdi_pipe_stop(struct sm8250_camss_rdi_pipe *pipe);

// Handles an IFE-lite0 bus write IRQ: marks completed frame READY and programs next QUEUED buffer.
// Returns number of completed frames processed (>= 0) or negative error code.
int sm8250_rdi_pipe_handle_irq(struct sm8250_camss_rdi_pipe *pipe, uint64_t now_ns);

// Dequeues the oldest READY frame (transitions READY -> IN_USE). Returns CAMSS_ERR_AGAIN if empty.
int sm8250_rdi_ring_dequeue(struct sm8250_camss_rdi_pipe *pipe, struct sm8250_rdi_frame *out_frame);

// Requeues a previously dequeued frame back to the DMA ring (transitions IN_USE -> QUEUED).
int sm8250_rdi_ring_requeue(struct sm8250_camss_rdi_pipe *pipe, uint8_t slot_index);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SM8250_CAMSS_H
