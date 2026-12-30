// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (kona) Venus 5.x video codec minimal bring-up & HFI Gen1 packet/queue helpers.
// Hardware evidence from enuma fdt-live.dts:
//   - qcom,vidc@aa00000  (reg = 0x0aa00000..0x0ab00000, IRQ SPI 0xae -> GIC INTID 206)
//   - qcom,venus@aab0000 (compatible = "qcom,pil-tz-generic", pas-id = 0x09)
//   - pil_video_region@86e00000 (reg = 0x86e00000..0x87300000, 5 MiB, no-map)
//   - qcom,videocc@abf0000 (reg = 0x0abf0000..0x0ac00000, xo/core/ahb @ 200 MHz)
//   - venus_ns SMMU-500 SID 0x2100 mask 0x400
// Strictly gated behind boot-arg enuma-venus=1 (default 0 / disabled).
#ifndef ENUMA_VENUS_CORE_H
#define ENUMA_VENUS_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical addresses from fdt-live.dts */
#define ENUMA_VIDC_BASE_PHYS            0x0AA00000ULL
#define ENUMA_VIDC_REG_SIZE             0x00100000ULL
#define ENUMA_VIDC_GIC_SPI              0x000000AEu
#define ENUMA_VIDC_GIC_INTID            (32u + ENUMA_VIDC_GIC_SPI) /* 206 */

#define ENUMA_VENUS_BASE_PHYS           0x0AAB0000ULL
#define ENUMA_VENUS_REG_SIZE            0x00002000ULL
#define ENUMA_VENUS_PAS_ID              0x09u

#define ENUMA_VENUS_PIL_PHYS            0x86E00000ULL
#define ENUMA_VENUS_PIL_SIZE            0x00500000ULL /* 5 MiB */

#define ENUMA_GCC_BASE_PHYS             0x00100000ULL
#define ENUMA_GCC_REG_SIZE              0x001F0000ULL

#define ENUMA_VIDEOCC_BASE_PHYS         0x0ABF0000ULL
#define ENUMA_VIDEOCC_REG_SIZE          0x00010000ULL
#define ENUMA_VENUS_CORE_FREQ_HZ        200000000u  /* 0x0bebc200 from fdt-live.dts */
#define ENUMA_VENUS_AHB_FREQ_HZ         200000000u

/* SMMU-500 non-secure context bank (from fdt-live.dts) */
#define ENUMA_VENUS_SMMU_NS_SID         0x2100u
#define ENUMA_VENUS_SMMU_NS_MASK        0x0400u

/* GCC video clock offsets (from upstream Linux gcc-sm8250.c) */
#define ENUMA_GCC_VIDEO_AHB_CBCR        0x0B004u
#define ENUMA_GCC_VIDEO_AXI0_CBCR       0x0B024u
#define ENUMA_GCC_VIDEO_XO_CBCR         0x0B03Cu

/* VIDEOCC GDSC & CBCR offsets (from fdt-live.dts & upstream Linux videocc-sm8250.c) */
#define ENUMA_VIDEOCC_PLL0_BASE         0x042Cu
#define ENUMA_PLL_OFF_MODE              0x00u
#define ENUMA_PLL_OFF_L_VAL             0x04u
#define ENUMA_PLL_OFF_CAL_L_VAL         0x08u
#define ENUMA_PLL_OFF_USER_CTL          0x0Cu
#define ENUMA_PLL_OFF_USER_CTL_U        0x10u
#define ENUMA_PLL_OFF_USER_CTL_U1       0x14u
#define ENUMA_PLL_OFF_CONFIG_CTL        0x18u
#define ENUMA_PLL_OFF_CONFIG_CTL_U      0x1Cu
#define ENUMA_PLL_OFF_CONFIG_CTL_U1     0x20u
#define ENUMA_PLL_OFF_STATUS            0x30u
#define ENUMA_PLL_OFF_OPMODE            0x38u
#define ENUMA_PLL_OFF_ALPHA_VAL         0x40u
#define ENUMA_VIDEOCC_MVS0_CMD_RCGR     0x0B94u
#define ENUMA_VIDEOCC_MVS0_CFG_RCGR     0x0B98u
#define ENUMA_VIDEOCC_MVS0C_GDSCR       0x0BF8u
#define ENUMA_VIDEOCC_MVS0C_CBCR        0x0C34u
#define ENUMA_VIDEOCC_MVS1C_GDSCR       0x0C98u
#define ENUMA_VIDEOCC_MVS0_GDSCR        0x0D18u
#define ENUMA_VIDEOCC_MVS0_CBCR         0x0D34u
#define ENUMA_VIDEOCC_MVS1_GDSCR        0x0D98u
#define ENUMA_VIDEOCC_AHB_CBCR          0x0E58u
#define ENUMA_VIDEOCC_XO_CBCR           0x0EECu

#define ENUMA_CBCR_CLK_ENABLE           (1u << 0)
#define ENUMA_CBCR_CLK_OFF              (1u << 31)
#define ENUMA_GDSCR_PWR_ON              (1u << 31)

/* SM8250 is V6 (HFI_VERSION_6XX / VPU_VERSION_IRIS2), relative to VIDC base (0x0AA00000) */
#define ENUMA_VIDC_CPU_CS_BASE          0x000A0000u
#define ENUMA_VIDC_CPU_IC_BASE          (ENUMA_VIDC_CPU_CS_BASE + 0x0138u)
#define ENUMA_VIDC_WRAPPER_BASE         0x000B0000u

#define ENUMA_VIDC_CPU_CS_A2HSOFTINTCLR (ENUMA_VIDC_CPU_CS_BASE + 0x001Cu)
#define ENUMA_VIDC_CTRL_INIT            (ENUMA_VIDC_CPU_CS_BASE + 0x0048u)
#define ENUMA_VIDC_CPU_CS_SCIACMDARG0   (ENUMA_VIDC_CPU_CS_BASE + 0x004Cu)
#define ENUMA_VIDC_CPU_CS_SCIACMDARG1   (ENUMA_VIDC_CPU_CS_BASE + 0x0050u)
#define ENUMA_VIDC_CPU_CS_SCIACMDARG2   (ENUMA_VIDC_CPU_CS_BASE + 0x0054u)
#define ENUMA_VIDC_CPU_CS_SCIACMDARG3   (ENUMA_VIDC_CPU_CS_BASE + 0x0058u)
#define ENUMA_VIDC_SFR_ADDR             (ENUMA_VIDC_CPU_CS_BASE + 0x005Cu)
#define ENUMA_VIDC_UC_REGION_ADDR       (ENUMA_VIDC_CPU_CS_BASE + 0x0064u)
#define ENUMA_VIDC_UC_REGION_SIZE       (ENUMA_VIDC_CPU_CS_BASE + 0x0068u)
#define ENUMA_VIDC_QTBL_ADDR            (ENUMA_VIDC_CPU_CS_BASE + 0x006Cu)
#define ENUMA_VIDC_QTBL_INFO            (ENUMA_VIDC_CPU_CS_BASE + 0x0070u)
#define ENUMA_VIDC_CPU_CS_H2XSOFTINTEN  (ENUMA_VIDC_CPU_CS_BASE + 0x0148u)
#define ENUMA_VIDC_CPU_CS_H2ASOFTINT    (ENUMA_VIDC_CPU_CS_BASE + 0x0150u)
#define ENUMA_VIDC_CPU_CS_X2RPMH        (ENUMA_VIDC_CPU_CS_BASE + 0x0168u)

#define ENUMA_VIDC_WRAPPER_INTR_STATUS  (ENUMA_VIDC_WRAPPER_BASE + 0x000Cu)
#define ENUMA_VIDC_WRAPPER_INTR_MASK    (ENUMA_VIDC_WRAPPER_BASE + 0x0010u)
#define ENUMA_VIDC_WRAPPER_INTR_CLEAR   (ENUMA_VIDC_WRAPPER_BASE + 0x0014u)
#define ENUMA_VIDC_WRAPPER_INTR_A2H_BIT (1u << 2)
#define ENUMA_VIDC_WRAPPER_INTR_WDT_BIT (1u << 3)

/* CTRL_INIT & SCIACMDARG0 (CTRL_STATUS) bits */
#define ENUMA_VIDC_CTRL_INIT_IDLE_MSG   (1u << 30)
#define ENUMA_VIDC_CTRL_INIT_READY      (1u << 0)
#define ENUMA_VIDC_CTRL_STATUS_ERR_MASK 0x0000000Fu
#define ENUMA_VIDC_CTRL_STATUS_READY    0x00000001u
#define ENUMA_VIDC_CTRL_STATUS_PC_READY 0x00000100u

/* HFI Gen1/V6 packet types (verified against upstream Linux hfi_cmds.h / hfi_msgs.h) */
#define ENUMA_HFI_CMD_SYS_INIT                 0x00010001u
#define ENUMA_HFI_CMD_SYS_PC_PREP              0x00010002u
#define ENUMA_HFI_CMD_SYS_SET_PROPERTY         0x00010005u
#define ENUMA_HFI_CMD_SYS_GET_PROPERTY         0x00010006u
#define ENUMA_HFI_CMD_SYS_SESSION_INIT         0x00010007u
#define ENUMA_HFI_CMD_SYS_SESSION_END          0x00010008u
#define ENUMA_HFI_CMD_SESSION_SET_PROPERTY     0x00011001u
#define ENUMA_HFI_CMD_SESSION_SET_BUFFERS      0x00011002u
#define ENUMA_HFI_CMD_SESSION_LOAD_RESOURCES   0x00211001u
#define ENUMA_HFI_CMD_SESSION_START            0x00211002u
#define ENUMA_HFI_CMD_SESSION_STOP             0x00211003u
#define ENUMA_HFI_CMD_SESSION_EMPTY_BUFFER     0x00211004u
#define ENUMA_HFI_CMD_SESSION_FILL_BUFFER      0x00211005u
#define ENUMA_HFI_CMD_SESSION_GET_PROPERTY     0x00211009u
#define ENUMA_HFI_CMD_SESSION_RELEASE_BUFFERS  0x0021100Bu
#define ENUMA_HFI_CMD_SESSION_RELEASE_RES      0x0021100Cu
#define ENUMA_HFI_CMD_SESSION_CONTINUE         0x0021100Du

#define ENUMA_HFI_MSG_SYS_INIT_DONE            0x00020001u
#define ENUMA_HFI_MSG_SYS_SESSION_INIT_DONE    0x00020006u
#define ENUMA_HFI_MSG_SYS_SESSION_END_DONE     0x00020007u
#define ENUMA_HFI_MSG_SYS_PROPERTY_INFO        0x0002000Au
#define ENUMA_HFI_MSG_EVENT_NOTIFY             0x00021001u
#define ENUMA_HFI_MSG_SESSION_LOAD_RES_DONE    0x00221001u
#define ENUMA_HFI_MSG_SESSION_START_DONE       0x00221002u
#define ENUMA_HFI_MSG_SESSION_STOP_DONE        0x00221003u
#define ENUMA_HFI_MSG_SESSION_EBD              0x00221007u
#define ENUMA_HFI_MSG_SESSION_FBD              0x00221008u
#define ENUMA_HFI_MSG_SESSION_PROPERTY_INFO    0x00221009u
#define ENUMA_HFI_MSG_SESSION_REL_RES_DONE     0x0022100Au
#define ENUMA_HFI_MSG_SESSION_REL_BUF_DONE     0x0022100Cu

/* Session domain & codec IDs (Linux hfi_helper.h) */
#define ENUMA_HFI_SESSION_TYPE_DEC                  0x00000002u
#define ENUMA_HFI_VIDEO_CODEC_H264                  0x00000002u
#define ENUMA_HFI_VIDEO_CODEC_HEVC                  0x00002000u
#define ENUMA_HFI_COLOR_FORMAT_NV12                 0x00000002u
#define ENUMA_HFI_COLOR_FORMAT_NV12_UBWC            0x00008002u
#define ENUMA_HFI_PROP_PARAM_FRAME_SIZE             0x00001001u
#define ENUMA_HFI_PROP_UNCOMPRESSED_FMT_SELECT      0x00001003u
#define ENUMA_HFI_PROP_PARAM_WORK_MODE              0x00001015u
#define ENUMA_HFI_PROP_PARAM_WORK_ROUTE             0x00001017u
#define ENUMA_HFI_PROP_PARAM_BUFFER_COUNT_ACTUAL    0x00201001u
#define ENUMA_HFI_PROP_PARAM_PLANE_CONSTRAINTS     0x00201002u
#define ENUMA_HFI_PROP_PARAM_BUFFER_SIZE_ACTUAL     0x0020100Cu
#define ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS   0x00202001u
#define ENUMA_HFI_PROP_PARAM_VDEC_MULTI_STREAM      0x01003001u
#define ENUMA_HFI_PROP_PARAM_VDEC_OUTPUT_ORDER      0x01203005u
#define ENUMA_HFI_OUTPUT_ORDER_DISPLAY              0x01000001u
#define ENUMA_HFI_OUTPUT_ORDER_DECODE               0x01000002u
#define ENUMA_HFI_BUFFER_INPUT                      0x00000001u
#define ENUMA_HFI_BUFFER_OUTPUT                     0x00000002u
#define ENUMA_HFI_BUFFER_OUTPUT2                    0x00000003u
#define ENUMA_HFI_BUFFER_INTERNAL_PERSIST           0x00000004u
#define ENUMA_HFI_BUFFER_INTERNAL_PERSIST_1         0x00000005u
#define ENUMA_HFI_BUFFER_INTERNAL_SCRATCH           0x00000006u
#define ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_1         0x00000007u
#define ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_2         0x00000008u

/* HFI system property IDs (verified from Linux hfi_helper.h) */
#define ENUMA_HFI_PROP_SYS_CODEC_POWER_PLANE_CTRL 0x00000005u
#define ENUMA_HFI_PROP_SYS_IMAGE_VERSION          0x00000006u

#define ENUMA_HFI_SYS_INIT_PKT_BYTES           12u
#define ENUMA_HFI_SYS_GET_PROP_PKT_BYTES       16u
#define ENUMA_HFI_SYS_SET_PWR_PKT_BYTES        20u
#define ENUMA_HFI_SESSION_INIT_PKT_BYTES       20u
#define ENUMA_HFI_SESSION_CMD_PKT_BYTES        12u
#define ENUMA_HFI_SESSION_GET_PROP_PKT_BYTES   20u
#define ENUMA_HFI_SESSION_SET_U32_PKT_BYTES    24u
#define ENUMA_HFI_SESSION_SET_FS_PKT_BYTES     32u
#define ENUMA_HFI_SESSION_SET_FMT_PKT_BYTES    28u
#define ENUMA_HFI_SESSION_SET_MS_PKT_BYTES     28u
#define ENUMA_HFI_SESSION_SET_BCNT_PKT_BYTES   32u
#define ENUMA_HFI_SESSION_SET_BSZ_PKT_BYTES    28u
#define ENUMA_HFI_SESSION_SET_BUF_PKT_BYTES    36u
#define ENUMA_HFI_SESSION_REL_BUF_PKT_BYTES    36u
#define ENUMA_HFI_SESSION_SET_PC_PKT_BYTES     60u
#define ENUMA_HFI_SESSION_ETB_PKT_BYTES        60u
#define ENUMA_HFI_SESSION_FTB_PKT_BYTES        44u
#define ENUMA_HFI_ARCH_TYPE_V5                 0u
#define ENUMA_HFI_ARCH_TYPE_OX                 1u

/* HFI Gen1 shared queue geometry */
#define ENUMA_HFI_IFACEQ_NUM             3u
#define ENUMA_HFI_IFACEQ_CMD_IDX         0u
#define ENUMA_HFI_IFACEQ_MSG_IDX         1u
#define ENUMA_HFI_IFACEQ_DBG_IDX         2u
#define ENUMA_HFI_IFACEQ_QUEUE_SIZE      (64u * 1024u) /* 64 KiB each */
#define ENUMA_HFI_SFR_SIZE               (4u * 1024u)  /* 4 KiB */
#define ENUMA_HFI_QUEUE_TABLE_OFFSET     0u
#define ENUMA_HFI_QUEUE_TABLE_BYTES      4096u
#define ENUMA_HFI_UC_REGION_SIZE         0x00100000u /* 1 MiB SHARED_QSIZE per Linux hfi_venus.c */
#define ENUMA_HFI_TOTAL_MEM_BYTES        ENUMA_HFI_UC_REGION_SIZE
#define ENUMA_HFI_SFR_OFFSET             (ENUMA_HFI_QUEUE_TABLE_BYTES + \
                                          ENUMA_HFI_IFACEQ_NUM * ENUMA_HFI_IFACEQ_QUEUE_SIZE)

/* SM8250 APPS SMMU-500 base */
#define ENUMA_APPS_SMMU_PHYS             0x15000000ULL
#define ENUMA_APPS_SMMU_SIZE             0x00100000ULL

/* HFI queue header flags (matches Linux hfi_venus.c IFACEQ_DFLT_QHDR) */
#define ENUMA_HFI_IFACEQ_DFLT_QHDR       0x01010000u

struct enuma_hfi_queue_table_header {
    uint32_t version;
    uint32_t size;
    uint32_t qhdr0_offset;
    uint32_t qhdr_size;
    uint32_t num_q;
    uint32_t num_active_q;
};

struct enuma_hfi_queue_header {
    uint32_t status;
    uint32_t start_addr;
    uint32_t type;
    uint32_t q_size;
    uint32_t pkt_size;
    uint32_t pkt_drop_cnt;
    uint32_t rx_wm;
    uint32_t tx_wm;
    uint32_t rx_req;
    uint32_t tx_req;
    uint32_t rx_irq_status;
    uint32_t tx_irq_status;
    uint32_t read_idx;
    uint32_t write_idx;
};

enum enuma_venus_state {
    ENUMA_VENUS_OFF = 0,
    ENUMA_VENUS_CLK_ON = 1,
    ENUMA_VENUS_FW_LOADED = 2,
    ENUMA_VENUS_HFI_READY = 3,
    ENUMA_VENUS_ERR = -1
};

struct enuma_hfi_sys_init_pkt {
    uint32_t size;
    uint32_t packet_type;
    uint32_t arch_type;
};

struct enuma_venus_ctx {
    int state;
    uint32_t last_err;
    uint32_t pas_id;
    uint32_t core_hz;
    uint32_t ahb_hz;
    uint32_t init_done_ok;
    char fw_ver[64];
};

void enuma_venus_init_ctx(struct enuma_venus_ctx *ctx);
int enuma_venus_encode_sys_init(uint8_t *out, size_t cap, uint32_t arch_type, size_t *out_len);
int enuma_venus_encode_sys_get_property(uint8_t *out, size_t cap, uint32_t prop_id, size_t *out_len);
int enuma_venus_encode_sys_power_control(uint8_t *out, size_t cap, uint32_t enable, size_t *out_len);
int enuma_venus_parse_sys_init_done(const uint8_t *buf, size_t len, uint32_t *out_err_type);
int enuma_venus_parse_sys_image_version(const uint8_t *buf, size_t len, char *out_ver, size_t cap);
int enuma_venus_validate_fw_bounds(size_t fw_size, size_t region_size);

/* HFI Gen1/V6 session lifecycle packet encoders & CRC32 helper */
int enuma_venus_encode_session_init(uint8_t *out, size_t cap, uint32_t session_id,
                                    uint32_t domain, uint32_t codec, size_t *out_len);
int enuma_venus_encode_session_cmd(uint8_t *out, size_t cap, uint32_t cmd_type,
                                   uint32_t session_id, size_t *out_len);
int enuma_venus_encode_set_u32_prop(uint8_t *out, size_t cap, uint32_t session_id,
                                    uint32_t prop_id, uint32_t val, size_t *out_len);
int enuma_venus_encode_set_frame_size(uint8_t *out, size_t cap, uint32_t session_id,
                                      uint32_t buffer_type, uint32_t width, uint32_t height,
                                      size_t *out_len);
int enuma_venus_encode_set_uncompressed_fmt(uint8_t *out, size_t cap, uint32_t session_id,
                                            uint32_t buffer_type, uint32_t color_fmt,
                                            size_t *out_len);
int enuma_venus_encode_set_multistream(uint8_t *out, size_t cap, uint32_t session_id,
                                       uint32_t buffer_type, uint32_t enable,
                                       size_t *out_len);
int enuma_venus_encode_set_buf_count(uint8_t *out, size_t cap, uint32_t session_id,
                                     uint32_t buffer_type, uint32_t count_actual,
                                     size_t *out_len);
int enuma_venus_encode_set_buf_size(uint8_t *out, size_t cap, uint32_t session_id,
                                    uint32_t buffer_type, uint32_t buf_size,
                                    size_t *out_len);
int enuma_venus_encode_session_get_prop(uint8_t *out, size_t cap, uint32_t session_id,
                                        uint32_t prop_id, size_t *out_len);
struct enuma_venus_reconf_state {
    uint32_t released_scratch;
    uint32_t kept_persist;
    uint32_t realloc_scratch;
    uint32_t out_count;
    uint32_t out2_count;
    uint32_t out_size;
    uint32_t out2_size;
    uint32_t reconf_done;
};

int enuma_venus_reconf_should_release(uint32_t buf_type);
int enuma_venus_encode_release_buffer(uint8_t *out, size_t cap, uint32_t session_id,
                                      uint32_t buffer_type, uint32_t buf_size,
                                      uint32_t buf_iova, uint32_t response_req,
                                      size_t *out_len);
int enuma_venus_encode_set_buffer(uint8_t *out, size_t cap, uint32_t session_id,
                                  uint32_t buffer_type, uint32_t buf_size,
                                  uint32_t buf_iova, size_t *out_len);
int enuma_venus_encode_set_plane_constraints(uint8_t *out, size_t cap, uint32_t session_id,
                                             uint32_t buffer_type, size_t *out_len);
struct enuma_hfi_fbd_info {
    uint32_t stream_id;
    uint32_t error_type;
    uint64_t timestamp;
    uint32_t flags;
    uint32_t filled_len;
    uint32_t offset;
    uint32_t output_tag;
};

int enuma_venus_encode_etb_ts(uint8_t *out, size_t cap, uint32_t session_id,
                              uint32_t buf_iova, uint32_t alloc_len, uint32_t filled_len,
                              uint32_t input_tag, uint32_t flags, uint64_t timestamp,
                              size_t *out_len);
int enuma_venus_encode_etb(uint8_t *out, size_t cap, uint32_t session_id,
                           uint32_t buf_iova, uint32_t alloc_len, uint32_t filled_len,
                           uint32_t input_tag, uint32_t flags, size_t *out_len);
int enuma_venus_parse_fbd(const uint8_t *buf, size_t len, struct enuma_hfi_fbd_info *out);
int enuma_venus_encode_ftb_stream(uint8_t *out, size_t cap, uint32_t session_id,
                                  uint32_t stream_id, uint32_t buf_iova, uint32_t alloc_len,
                                  uint32_t output_tag, size_t *out_len);
int enuma_venus_encode_ftb(uint8_t *out, size_t cap, uint32_t session_id,
                           uint32_t buf_iova, uint32_t alloc_len, uint32_t output_tag,
                           size_t *out_len);
uint32_t enuma_venus_crc32(const uint8_t *data, size_t len);

/* HFI Gen1 shared-memory queue table & circular ring helpers */
int enuma_hfi_init_queue_table(uint8_t *base, size_t total_bytes, uint32_t base_iova);
struct enuma_hfi_queue_header *enuma_hfi_get_qhdr(uint8_t *base, uint32_t q_idx);
int enuma_hfi_queue_write(uint8_t *base, uint32_t q_idx, const uint8_t *pkt, size_t pkt_bytes);
int enuma_hfi_queue_read(uint8_t *base, uint32_t q_idx, uint8_t *out_pkt, size_t out_cap, size_t *out_len);
int enuma_venus_sample_is_all_zero(const uint8_t *y_head, const uint8_t *y_mid,
                                   const uint8_t *uv_head, uint32_t sample_len);

static inline uint32_t enuma_venus_irq_mask_update(uint32_t intr_status, uint32_t cur_mask)
{
    uint32_t non_a2h = intr_status & ~ENUMA_VIDC_WRAPPER_INTR_A2H_BIT;
    return non_a2h ? (cur_mask | non_a2h) : cur_mask;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_VENUS_CORE_H */
