// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 read-only Adreno A650 UBWC 4.0 (BGRA8888/RGBX8888, 4bpp) decoder
// for zero-interference COM4 snap frame capture.
#ifndef ENUMA_UBWC_DECODE_H
#define ENUMA_UBWC_DECODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_UBWC4_BLOCK_W      16u
#define ENUMA_UBWC4_BLOCK_H      4u
#define ENUMA_UBWC4_CPP          4u
#define ENUMA_UBWC4_BLOCK_BYTES  256u
#define ENUMA_UBWC4_MAX_WIDTH    4096u
#define ENUMA_UBWC4_MAX_HEIGHT   4096u

struct enuma_ubwc_geom {
    uint32_t width;
    uint32_t height;
    uint32_t pixel_offset;
    uint32_t pixel_pitch;
    uint32_t flag_pitch;
    uint32_t total_bytes;
    uint32_t bank_mask;  /* 0 disables DDR bank swizzle; else bitmask on macrotile y */
    uint32_t bank_shift; /* left shift applied to (by >> 2) bank bits */
};

struct enuma_ubwc_stats {
    uint32_t blocks_total;
    uint32_t flags_zero;
    uint32_t flags_one;
    uint32_t flags_const;
    uint32_t flags_uncomp;
    uint32_t flags_comp;
};

typedef int (*enuma_ubwc_read_fn)(void *ctx, uint64_t off, void *dst, size_t len);

static inline int enuma_ubwc4_geom_valid(const struct enuma_ubwc_geom *g)
{
    if (!g) return 0;
    if (g->width == 0u || g->height == 0u ||
        g->width > ENUMA_UBWC4_MAX_WIDTH || g->height > ENUMA_UBWC4_MAX_HEIGHT) {
        return 0;
    }
    if (g->pixel_pitch < g->width * ENUMA_UBWC4_CPP) return 0;
    if ((g->pixel_pitch & 255u) != 0u) return 0;
    if (g->flag_pitch == 0u) return 0;
    if (g->total_bytes <= g->pixel_offset) return 0;
    uint32_t bx_cnt = (g->width + ENUMA_UBWC4_BLOCK_W - 1u) / ENUMA_UBWC4_BLOCK_W;
    uint32_t by_cnt = (g->height + ENUMA_UBWC4_BLOCK_H - 1u) / ENUMA_UBWC4_BLOCK_H;
    if (g->flag_pitch < bx_cnt) return 0;
    uint64_t flag_end = (uint64_t)(by_cnt - 1u) * (uint64_t)g->flag_pitch + (uint64_t)bx_cnt;
    if (flag_end > (uint64_t)g->pixel_offset) return 0;
    return 1;
}

static inline uint32_t enuma_ubwc4_pixel_offset_in_block(uint32_t px, uint32_t py)
{
    return (px & 1u) |
           ((py & 1u) << 1u) |
           (((px & 2u) >> 1u) << 2u) |
           (((py & 2u) >> 1u) << 3u) |
           (((px & 0x1cu) >> 2u) << 4u) |
           (((py & 4u) >> 2u) << 7u);
}

static inline uint64_t enuma_ubwc4_flag_offset(const struct enuma_ubwc_geom *g,
                                               uint32_t bx, uint32_t by)
{
    return (uint64_t)by * (uint64_t)g->flag_pitch + (uint64_t)bx;
}

/* Adreno A6xx 4-channel macrotile offset for 4bpp (16x4 = 256 B) tiles. */
static inline uint64_t enuma_ubwc4_tile_offset(const struct enuma_ubwc_geom *g,
                                               uint32_t bx, uint32_t by)
{
    const uint32_t mt_stride = g->pixel_pitch / ENUMA_UBWC4_BLOCK_BYTES;
    const uint32_t mt_y = by >> 2u;
    const uint32_t x_xor = (((bx & 1u) * 7u) ^ (bx & 2u) ^ ((bx >> 1u) << 3u)) << 8u;
    const uint32_t y_xor = (((by & 1u) * 6u) ^ (((by & 2u) >> 1u) * 3u)) << 8u;
    uint32_t rel = (mt_y * (mt_stride * 4096u)) + (x_xor ^ y_xor);
    if (g->bank_mask != 0u) {
        const uint32_t swiz = (mt_y & g->bank_mask) << g->bank_shift;
        rel ^= swiz;
    }
    return (uint64_t)g->pixel_offset + (uint64_t)rel;
}

static inline uint32_t enuma_ubwc4_read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static inline void enuma_ubwc4_decode_block_row(uint8_t flag,
                                                const uint8_t tile[ENUMA_UBWC4_BLOCK_BYTES],
                                                uint32_t row_in_block,
                                                uint32_t out_bgra[ENUMA_UBWC4_BLOCK_W],
                                                struct enuma_ubwc_stats *stats)
{
    const uint32_t py = row_in_block & (ENUMA_UBWC4_BLOCK_H - 1u);
    if (stats) stats->blocks_total++;

    if (flag == 0x00u) {
        if (stats) stats->flags_zero++;
        for (uint32_t px = 0u; px < ENUMA_UBWC4_BLOCK_W; ++px) {
            out_bgra[px] = 0x00000000u;
        }
        return;
    }
    if (flag == 0x01u) {
        if (stats) stats->flags_one++;
        for (uint32_t px = 0u; px < ENUMA_UBWC4_BLOCK_W; ++px) {
            out_bgra[px] = 0xFFFFFFFFu;
        }
        return;
    }
    if (flag == 0x02u) {
        if (stats) stats->flags_const++;
        const uint32_t c = enuma_ubwc4_read_le32(tile);
        for (uint32_t px = 0u; px < ENUMA_UBWC4_BLOCK_W; ++px) {
            out_bgra[px] = c;
        }
        return;
    }
    if (flag == 0x1Fu) {
        if (stats) stats->flags_uncomp++;
        for (uint32_t px = 0u; px < ENUMA_UBWC4_BLOCK_W; ++px) {
            const uint32_t idx = enuma_ubwc4_pixel_offset_in_block(px, py);
            out_bgra[px] = enuma_ubwc4_read_le32(&tile[idx * ENUMA_UBWC4_CPP]);
        }
        return;
    }

    /* Compressed UBWC 4.0 block (0x03..0x1E): read-only best-effort base/sub-block color
     * sampling without ever modifying the source framebuffer or reading out of bounds. */
    if (stats) stats->flags_comp++;
    for (uint32_t px = 0u; px < ENUMA_UBWC4_BLOCK_W; ++px) {
        const uint32_t off = ((px >> 2u) * 4u) & (ENUMA_UBWC4_BLOCK_BYTES - 4u);
        out_bgra[px] = enuma_ubwc4_read_le32(&tile[off]) | 0xFF000000u;
    }
}

static inline int enuma_ubwc4_decode_row(const struct enuma_ubwc_geom *g,
                                         uint32_t y,
                                         enuma_ubwc_read_fn read_fn,
                                         void *ctx,
                                         uint8_t *out_row_bgra,
                                         size_t out_row_bytes,
                                         struct enuma_ubwc_stats *stats)
{
    if (!enuma_ubwc4_geom_valid(g) || !read_fn || !out_row_bgra) return -1;
    if (y >= g->height) return -1;
    const size_t need_bytes = (size_t)g->width * ENUMA_UBWC4_CPP;
    if (out_row_bytes < need_bytes) return -1;

    const uint32_t by = y / ENUMA_UBWC4_BLOCK_H;
    const uint32_t py = y % ENUMA_UBWC4_BLOCK_H;
    const uint32_t bx_cnt = (g->width + ENUMA_UBWC4_BLOCK_W - 1u) / ENUMA_UBWC4_BLOCK_W;

    for (uint32_t bx = 0u; bx < bx_cnt; ++bx) {
        const uint64_t foff = enuma_ubwc4_flag_offset(g, bx, by);
        uint8_t flag = 0x1Fu;
        if (foff >= (uint64_t)g->total_bytes || read_fn(ctx, foff, &flag, 1u) != 0) {
            return -1;
        }
        uint8_t tile[ENUMA_UBWC4_BLOCK_BYTES];
        uint32_t blk_px[ENUMA_UBWC4_BLOCK_W];
        if (flag == 0x00u || flag == 0x01u) {
            /* No payload read needed for solid zero/one flags. */
            tile[0] = 0u;
            enuma_ubwc4_decode_block_row(flag, tile, py, blk_px, stats);
        } else {
            const uint64_t toff = enuma_ubwc4_tile_offset(g, bx, by);
            if (toff + ENUMA_UBWC4_BLOCK_BYTES > (uint64_t)g->total_bytes ||
                read_fn(ctx, toff, tile, sizeof(tile)) != 0) {
                return -1;
            }
            enuma_ubwc4_decode_block_row(flag, tile, py, blk_px, stats);
        }

        const uint32_t dst_x = bx * ENUMA_UBWC4_BLOCK_W;
        const uint32_t copy_w = (dst_x + ENUMA_UBWC4_BLOCK_W <= g->width)
                                    ? ENUMA_UBWC4_BLOCK_W
                                    : (g->width - dst_x);
        uint8_t *dst = out_row_bgra + (size_t)dst_x * ENUMA_UBWC4_CPP;
        for (uint32_t px = 0u; px < copy_w; ++px) {
            const uint32_t v = blk_px[px];
            dst[px * 4u + 0u] = (uint8_t)(v & 0xFFu);
            dst[px * 4u + 1u] = (uint8_t)((v >> 8u) & 0xFFu);
            dst[px * 4u + 2u] = (uint8_t)((v >> 16u) & 0xFFu);
            dst[px * 4u + 3u] = (uint8_t)((v >> 24u) & 0xFFu);
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_UBWC_DECODE_H */
