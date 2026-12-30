// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "EnumaUbwcDecode.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

struct mock_buf {
    uint8_t *data;
    size_t len;
};

static int mock_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    const struct mock_buf *mb = (const struct mock_buf *)ctx;
    if (off > mb->len || len > mb->len - (size_t)off) return -1;
    memcpy(dst, mb->data + (size_t)off, len);
    return 0;
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static void test_pixel_offset_bijection(void)
{
    uint8_t seen[64];
    memset(seen, 0, sizeof(seen));
    for (uint32_t py = 0u; py < 4u; ++py) {
        for (uint32_t px = 0u; px < 16u; ++px) {
            uint32_t idx = enuma_ubwc4_pixel_offset_in_block(px, py);
            assert(idx < 64u);
            assert(seen[idx] == 0u);
            seen[idx] = 1u;
        }
    }
}

static void test_macrotile_uniqueness(void)
{
    struct enuma_ubwc_geom g = {
        .width = 64u,
        .height = 16u,
        .pixel_offset = 0x1000u,
        .pixel_pitch = 256u,
        .flag_pitch = 4u,
        .total_bytes = 0x2000u,
        .bank_mask = 0u,
        .bank_shift = 0u,
    };
    uint8_t seen[16];
    memset(seen, 0, sizeof(seen));
    for (uint32_t by = 0u; by < 4u; ++by) {
        for (uint32_t bx = 0u; bx < 4u; ++bx) {
            uint64_t off = enuma_ubwc4_tile_offset(&g, bx, by);
            assert(off >= g.pixel_offset);
            uint64_t idx = (off - g.pixel_offset) / 256u;
            assert(idx < 16u);
            assert(seen[idx] == 0u);
            seen[idx] = 1u;
        }
    }
}

static void test_invalid_geom_rejected(void)
{
    struct enuma_ubwc_geom g = {
        .width = 1600u,
        .height = 2560u,
        .pixel_offset = 0x14000u,
        .pixel_pitch = 6400u,
        .flag_pitch = 100u,
        .total_bytes = 0x1000000u,
    };
    assert(enuma_ubwc4_geom_valid(&g) == 1);
    g.pixel_pitch = 6401u;
    assert(enuma_ubwc4_geom_valid(&g) == 0);
    g.pixel_pitch = 6400u;
    g.total_bytes = 0x14000u;
    assert(enuma_ubwc4_geom_valid(&g) == 0);
    g.total_bytes = 0x1000000u;
    g.flag_pitch = 10u;
    assert(enuma_ubwc4_geom_valid(&g) == 0);
    assert(enuma_ubwc4_geom_valid(NULL) == 0);
}

static void test_decode_row_all_flags(void)
{
    static uint8_t backing[0x4000];
    memset(backing, 0, sizeof(backing));
    struct enuma_ubwc_geom g = {
        .width = 64u,
        .height = 8u,
        .pixel_offset = 0x1000u,
        .pixel_pitch = 256u,
        .flag_pitch = 4u,
        .total_bytes = sizeof(backing),
    };
    /* Row 0 blocks: bx=0 zero(0x00), bx=1 one(0x01), bx=2 const(0x02), bx=3 uncomp(0x1F) */
    backing[enuma_ubwc4_flag_offset(&g, 0u, 0u)] = 0x00u;
    backing[enuma_ubwc4_flag_offset(&g, 1u, 0u)] = 0x01u;
    backing[enuma_ubwc4_flag_offset(&g, 2u, 0u)] = 0x02u;
    backing[enuma_ubwc4_flag_offset(&g, 3u, 0u)] = 0x1Fu;

    write_le32(&backing[enuma_ubwc4_tile_offset(&g, 2u, 0u)], 0xFF112233u);
    uint64_t t3 = enuma_ubwc4_tile_offset(&g, 3u, 0u);
    for (uint32_t px = 0u; px < 16u; ++px) {
        uint32_t idx = enuma_ubwc4_pixel_offset_in_block(px, 2u);
        write_le32(&backing[t3 + idx * 4u], 0xAA000000u | (px << 8u) | px);
    }

    struct mock_buf mb = { backing, sizeof(backing) };
    struct enuma_ubwc_stats st;
    memset(&st, 0, sizeof(st));
    uint8_t row[64u * 4u];
    assert(enuma_ubwc4_decode_row(&g, 2u, mock_read, &mb, row, sizeof(row), &st) == 0);
    assert(st.blocks_total == 4u);
    assert(st.flags_zero == 1u);
    assert(st.flags_one == 1u);
    assert(st.flags_const == 1u);
    assert(st.flags_uncomp == 1u);
    assert(st.flags_comp == 0u);

    for (uint32_t px = 0u; px < 16u; ++px) {
        assert(enuma_ubwc4_read_le32(&row[px * 4u]) == 0x00000000u);
        assert(enuma_ubwc4_read_le32(&row[(16u + px) * 4u]) == 0xFFFFFFFFu);
        assert(enuma_ubwc4_read_le32(&row[(32u + px) * 4u]) == 0xFF112233u);
        assert(enuma_ubwc4_read_le32(&row[(48u + px) * 4u]) == (0xAA000000u | (px << 8u) | px));
    }

    /* Compressed flag path never crashes or reads OOB */
    backing[enuma_ubwc4_flag_offset(&g, 0u, 1u)] = 0x07u;
    memset(&st, 0, sizeof(st));
    assert(enuma_ubwc4_decode_row(&g, 4u, mock_read, &mb, row, sizeof(row), &st) == 0);
    assert(st.flags_comp == 1u);
}

int main(void)
{
    test_pixel_offset_bijection();
    test_macrotile_uniqueness();
    test_invalid_geom_rejected();
    test_decode_row_all_flags();
    printf("PASS test_ubwc_decode\n");
    return 0;
}
