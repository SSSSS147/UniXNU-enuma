// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan unit test for SM8250-AC Venus core HFI Gen1 helpers & queue rings.
#include "EnumaVenusCore.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    struct enuma_venus_ctx ctx;
    enuma_venus_init_ctx(&ctx);
    assert(ctx.state == ENUMA_VENUS_OFF);
    assert(ctx.pas_id == 0x09u);
    assert(ctx.core_hz == 200000000u);
    assert(ctx.ahb_hz == 200000000u);

    uint8_t buf[32];
    size_t len = 0u;
    assert(enuma_venus_encode_sys_init(buf, 8u, ENUMA_HFI_ARCH_TYPE_V5, &len) == -1);
    assert(enuma_venus_encode_sys_init(buf, sizeof(buf), ENUMA_HFI_ARCH_TYPE_V5, &len) == 0);
    assert(len == ENUMA_HFI_SYS_INIT_PKT_BYTES);

    assert(ENUMA_HFI_CMD_SYS_SET_PROPERTY == 0x00010005u);
    assert(ENUMA_HFI_CMD_SYS_GET_PROPERTY == 0x00010006u);
    assert(ENUMA_HFI_VIDEO_CODEC_HEVC == 0x00002000u);
    assert(ENUMA_HFI_SESSION_ETB_PKT_BYTES == 60u);

    assert(enuma_venus_encode_sys_get_property(buf, 8u, ENUMA_HFI_PROP_SYS_IMAGE_VERSION, &len) == -1);
    assert(enuma_venus_encode_sys_get_property(buf, sizeof(buf), ENUMA_HFI_PROP_SYS_IMAGE_VERSION, &len) == 0);
    assert(len == ENUMA_HFI_SYS_GET_PROP_PKT_BYTES);
    assert(buf[4] == 0x06u && buf[5] == 0x00u && buf[6] == 0x01u && buf[7] == 0x00u);

    assert(enuma_venus_encode_sys_power_control(buf, 12u, 0u, &len) == -1);
    assert(enuma_venus_encode_sys_power_control(buf, sizeof(buf), 0u, &len) == 0);
    assert(len == ENUMA_HFI_SYS_SET_PWR_PKT_BYTES);
    assert(buf[4] == 0x05u && buf[5] == 0x00u && buf[6] == 0x01u && buf[7] == 0x00u);
    assert(buf[12] == ENUMA_HFI_PROP_SYS_CODEC_POWER_PLANE_CTRL);
    assert(buf[16] == 0u);

    /* Craft valid SYS_INIT_DONE response */
    uint8_t resp[16];
    memset(resp, 0, sizeof(resp));
    resp[0] = 16u; /* size */
    resp[4] = 0x01u; resp[5] = 0x00u; resp[6] = 0x02u; resp[7] = 0x00u; /* ENUMA_HFI_MSG_SYS_INIT_DONE */
    uint32_t err_type = 0xFFFFFFFFu;
    assert(enuma_venus_parse_sys_init_done(resp, sizeof(resp), &err_type) == 0);
    assert(err_type == 0u);

    /* Bad error code */
    resp[8] = 5u;
    assert(enuma_venus_parse_sys_init_done(resp, sizeof(resp), &err_type) == -4);
    assert(err_type == 5u);

    /* Truncated / wrong type */
    assert(enuma_venus_parse_sys_init_done(resp, 8u, &err_type) == -1);
    resp[0] = 32u;
    assert(enuma_venus_parse_sys_init_done(resp, sizeof(resp), &err_type) == -2);

    /* Parse SYS_PROPERTY_INFO image version (0x0002000A, data starts at +16 per Linux hfi_msgs.c) */
    uint8_t vpkt[40];
    memset(vpkt, 0, sizeof(vpkt));
    vpkt[0] = sizeof(vpkt);
    vpkt[4] = 0x0Au; vpkt[5] = 0x00u; vpkt[6] = 0x02u; vpkt[7] = 0x00u; /* PROPERTY_INFO */
    vpkt[8] = 1u;
    vpkt[12] = ENUMA_HFI_PROP_SYS_IMAGE_VERSION;
    memcpy(vpkt + 16, "14:VIDEO.VE.5.4-00012", 21);
    char ver[64];
    assert(enuma_venus_parse_sys_image_version(vpkt, sizeof(vpkt), ver, sizeof(ver)) == 0);
    assert(strcmp(ver, "14:VIDEO.VE.5.4-00012") == 0);

    /* Session lifecycle encoders + CRC32 */
    uint8_t spkt[64];
    size_t slen = 0u;
    assert(enuma_venus_encode_session_init(spkt, 8u, 1u, ENUMA_HFI_SESSION_TYPE_DEC,
                                           ENUMA_HFI_VIDEO_CODEC_H264, &slen) == -1);
    assert(enuma_venus_encode_session_init(spkt, sizeof(spkt), 1u, ENUMA_HFI_SESSION_TYPE_DEC,
                                           ENUMA_HFI_VIDEO_CODEC_H264, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_INIT_PKT_BYTES);
    assert(enuma_venus_encode_session_cmd(spkt, sizeof(spkt), ENUMA_HFI_CMD_SESSION_START, 1u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_CMD_PKT_BYTES);
    assert(enuma_venus_encode_set_u32_prop(spkt, sizeof(spkt), 1u, ENUMA_HFI_PROP_PARAM_WORK_ROUTE, 4u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_U32_PKT_BYTES);
    assert(enuma_venus_encode_set_multistream(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_OUTPUT2, 1u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_MS_PKT_BYTES);
    assert(enuma_venus_encode_set_buf_count(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_INPUT, 4u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_BCNT_PKT_BYTES);
    assert(spkt[24] == 4u && spkt[28] == 4u);
    assert(enuma_venus_encode_set_buf_size(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_OUTPUT2, 131072u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_BSZ_PKT_BYTES);
    assert(enuma_venus_encode_session_get_prop(spkt, sizeof(spkt), 1u, ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_GET_PROP_PKT_BYTES);
    assert(enuma_venus_encode_set_buffer(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_INTERNAL_SCRATCH, 4096u, 0x80200000u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_BUF_PKT_BYTES);
    assert(enuma_venus_encode_release_buffer(spkt, 16u, 1u, ENUMA_HFI_BUFFER_INTERNAL_SCRATCH, 4096u, 0x80200000u, 1u, &slen) == -1);
    assert(enuma_venus_encode_release_buffer(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_INTERNAL_SCRATCH, 4096u, 0x80200000u, 1u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_REL_BUF_PKT_BYTES);
    assert(spkt[4] == 0x0Bu && spkt[5] == 0x10u && spkt[6] == 0x21u && spkt[7] == 0x00u);
    assert(spkt[24] == 1u && spkt[28] == 1u);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_INTERNAL_PERSIST) == 0);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_INTERNAL_PERSIST_1) == 0);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_INTERNAL_SCRATCH) == 1);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_1) == 1);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_2) == 1);
    assert(enuma_venus_reconf_should_release(ENUMA_HFI_BUFFER_OUTPUT) == 0);
    assert(enuma_venus_encode_set_plane_constraints(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_OUTPUT2, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_PC_PKT_BYTES);
    assert(enuma_venus_encode_ftb_stream(spkt, sizeof(spkt), 1u, 1u, 0x80100000u, 131072u, 9u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_FTB_PKT_BYTES && spkt[12] == 1u);
    assert(enuma_venus_encode_set_frame_size(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_INPUT, 64u, 64u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_FS_PKT_BYTES);
    assert(enuma_venus_encode_set_uncompressed_fmt(spkt, sizeof(spkt), 1u, ENUMA_HFI_BUFFER_OUTPUT,
                                                   ENUMA_HFI_COLOR_FORMAT_NV12, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_SET_FMT_PKT_BYTES);
    assert(ENUMA_HFI_PROP_SYS_IMAGE_VERSION == 0x6u);
    assert(enuma_venus_encode_etb(spkt, sizeof(spkt), 1u, 0x80000000u, 65536u, 1695u, 7u, 1u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_ETB_PKT_BYTES);
    assert(enuma_venus_encode_ftb(spkt, sizeof(spkt), 1u, 0x80100000u, 131072u, 9u, &slen) == 0);
    assert(slen == ENUMA_HFI_SESSION_FTB_PKT_BYTES);
    assert(spkt[12] == 0u && spkt[13] == 0u && spkt[14] == 0u && spkt[15] == 0u); /* stream_id = 0 */
    assert(enuma_venus_crc32((const uint8_t *)"123456789", 9u) == 0xCBF43926u);

    /* Firmware bounds checks */
    assert(enuma_venus_validate_fw_bounds(0u, 1024u) == -1);
    assert(enuma_venus_validate_fw_bounds(32u, 1024u) == -2);
    assert(enuma_venus_validate_fw_bounds(2048u, 1024u) == -1);
    assert(enuma_venus_validate_fw_bounds(942752u, ENUMA_VENUS_PIL_SIZE) == 0);

    /* HFI Gen1 shared-memory queue table & wrap-around ring test */
    uint8_t *qmem = (uint8_t *)malloc(ENUMA_HFI_TOTAL_MEM_BYTES);
    assert(qmem != NULL);
    assert(enuma_hfi_init_queue_table(qmem, 1024u, 0x25800000u) == -1);
    assert(enuma_hfi_init_queue_table(qmem, ENUMA_HFI_TOTAL_MEM_BYTES, 0x25800000u) == 0);

    struct enuma_hfi_queue_header *qh = enuma_hfi_get_qhdr(qmem, ENUMA_HFI_IFACEQ_CMD_IDX);
    assert(qh != NULL && qh->q_size == ENUMA_HFI_IFACEQ_QUEUE_SIZE / 4u);
    assert(qh->start_addr == 0x25800000u + ENUMA_HFI_QUEUE_TABLE_BYTES);

    /* Force wrap-around near end of queue */
    uint32_t q_words = qh->q_size;
    qh->read_idx = q_words - 2u;
    qh->write_idx = q_words - 2u;

    uint8_t tx_pkt[16];
    size_t tx_len = 0u;
    assert(enuma_venus_encode_sys_get_property(tx_pkt, sizeof(tx_pkt),
                                               ENUMA_HFI_PROP_SYS_IMAGE_VERSION, &tx_len) == 0);
    assert(enuma_hfi_queue_write(qmem, ENUMA_HFI_IFACEQ_CMD_IDX, tx_pkt, tx_len) == 0);
    assert(qh->write_idx == 2u); /* wrapped past end */

    uint8_t rx_pkt[32];
    size_t rx_len = 0u;
    assert(enuma_hfi_queue_read(qmem, ENUMA_HFI_IFACEQ_CMD_IDX, rx_pkt, sizeof(rx_pkt), &rx_len) == 0);
    assert(rx_len == tx_len);
    assert(memcmp(rx_pkt, tx_pkt, tx_len) == 0);
    assert(enuma_hfi_queue_read(qmem, ENUMA_HFI_IFACEQ_CMD_IDX, rx_pkt, sizeof(rx_pkt), &rx_len) == 1);

    /* Invalid alignment rejected */
    assert(enuma_hfi_queue_write(qmem, ENUMA_HFI_IFACEQ_CMD_IDX, tx_pkt, 13u) == -1);

    /* ETB 64-bit timestamp encode + FBD parse roundtrip */
    {
        uint8_t etb[ENUMA_HFI_SESSION_ETB_PKT_BYTES];
        size_t elen = 0u;
        const uint64_t ts = 0x0123456789ABCDEFULL;
        assert(enuma_venus_encode_etb_ts(etb, sizeof(etb), 0x300u, 0x26000000u,
                                         65536u, 1024u, 2u, 0x10u, ts, &elen) == 0);
        assert(elen == ENUMA_HFI_SESSION_ETB_PKT_BYTES);
        assert(etb[12] == 0x67u && etb[15] == 0x01u); /* time_stamp_hi LE */
        assert(etb[16] == 0xEFu && etb[19] == 0x89u); /* time_stamp_lo LE */

        uint8_t fbd[84];
        memset(fbd, 0, sizeof(fbd));
        fbd[0] = 84u;
        fbd[4] = 0x08u; fbd[5] = 0x10u; fbd[6] = 0x22u; fbd[7] = 0x00u; /* FBD */
        fbd[12] = 1u; /* stream_id = 1 (OPB) */
        fbd[20] = 0u; /* error_type = 0 */
        memcpy(fbd + 24, etb + 12, 8); /* timestamp hi/lo */
        fbd[32] = 1u; /* EOS flag */
        fbd[52] = 0x00u; fbd[53] = 0x40u; fbd[54] = 0x02u; /* filled_len = 0x24000 */
        fbd[56] = 0u; /* offset */
        fbd[80] = 5u; /* output_tag */
        struct enuma_hfi_fbd_info fi;
        assert(enuma_venus_parse_fbd(fbd, sizeof(fbd), &fi) == 0);
        assert(fi.stream_id == 1u && fi.error_type == 0u && fi.timestamp == ts);
        assert(fi.flags == 1u && fi.filled_len == 0x24000u && fi.offset == 0u && fi.output_tag == 5u);
        assert(enuma_venus_parse_fbd(fbd, 64u, &fi) == -1);
    }

    /* HFI V6 VDEC output order (both display order and decode order encodings) */
    {
        uint8_t opkt[ENUMA_HFI_SESSION_SET_U32_PKT_BYTES];
        size_t olen = 0u;
        assert(enuma_venus_encode_set_u32_prop(opkt, sizeof(opkt), 0x300u,
                                               ENUMA_HFI_PROP_PARAM_VDEC_OUTPUT_ORDER,
                                               ENUMA_HFI_OUTPUT_ORDER_DISPLAY, &olen) == 0);
        assert(olen == 24u);
        assert(opkt[16] == 0x05u && opkt[17] == 0x30u && opkt[18] == 0x20u && opkt[19] == 0x01u);
        assert(opkt[20] == 0x01u && opkt[21] == 0x00u && opkt[22] == 0x00u && opkt[23] == 0x01u);

        assert(enuma_venus_encode_set_u32_prop(opkt, sizeof(opkt), 0x300u,
                                               ENUMA_HFI_PROP_PARAM_VDEC_OUTPUT_ORDER,
                                               ENUMA_HFI_OUTPUT_ORDER_DECODE, &olen) == 0);
        assert(olen == 24u);
        assert(opkt[16] == 0x05u && opkt[17] == 0x30u && opkt[18] == 0x20u && opkt[19] == 0x01u);
        assert(opkt[20] == 0x02u && opkt[21] == 0x00u && opkt[22] == 0x00u && opkt[23] == 0x01u);
    }

    /* All-zero NV12 green-frame detector */
    {
        uint8_t zeros[64];
        uint8_t luma_blk[64];
        uint8_t chroma_blk[64];
        memset(zeros, 0, sizeof(zeros));
        memset(luma_blk, 0x10, sizeof(luma_blk));   /* video-range black Y=16 */
        memset(chroma_blk, 0x80, sizeof(chroma_blk)); /* neutral chroma UV=128 */
        assert(enuma_venus_sample_is_all_zero(zeros, zeros, zeros, 64u) == 1);
        assert(enuma_venus_sample_is_all_zero(luma_blk, luma_blk, chroma_blk, 64u) == 0);
        assert(enuma_venus_sample_is_all_zero(luma_blk, zeros, zeros, 64u) == 0);
        assert(enuma_venus_sample_is_all_zero(zeros, zeros, chroma_blk, 64u) == 0);
        assert(enuma_venus_sample_is_all_zero(NULL, zeros, zeros, 64u) == 0);
        assert(enuma_venus_sample_is_all_zero(zeros, zeros, zeros, 0u) == 0);
    }

    /* WRAPPER_INTR_MASK storm guard */
    {
        uint32_t base_mask = 0xFFFFu & ~(ENUMA_VIDC_WRAPPER_INTR_A2H_BIT | ENUMA_VIDC_WRAPPER_INTR_WDT_BIT);
        assert(enuma_venus_irq_mask_update(ENUMA_VIDC_WRAPPER_INTR_A2H_BIT, base_mask) == base_mask);
        assert(enuma_venus_irq_mask_update(0u, base_mask) == base_mask);
        uint32_t wdt_masked = enuma_venus_irq_mask_update(ENUMA_VIDC_WRAPPER_INTR_WDT_BIT, base_mask);
        assert((wdt_masked & ENUMA_VIDC_WRAPPER_INTR_WDT_BIT) != 0u);
        assert((wdt_masked & ENUMA_VIDC_WRAPPER_INTR_A2H_BIT) == 0u);
        uint32_t both_masked = enuma_venus_irq_mask_update(
            ENUMA_VIDC_WRAPPER_INTR_A2H_BIT | ENUMA_VIDC_WRAPPER_INTR_WDT_BIT | (1u << 5), base_mask);
        assert((both_masked & ENUMA_VIDC_WRAPPER_INTR_WDT_BIT) != 0u);
        assert((both_masked & (1u << 5)) != 0u);
        assert((both_masked & ENUMA_VIDC_WRAPPER_INTR_A2H_BIT) == 0u);
    }

    free(qmem);
    printf("ALL VENUS CORE UNIT TESTS PASSED\n");
    return 0;
}
