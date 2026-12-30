/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C11 format, validation, and path helpers for persistent derived 4K code-signature hash cache. */
#ifndef ENUMA_CS4K_CACHE_H
#define ENUMA_CS4K_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_CS4K_CACHE_MAGIC     0x4B345343u /* "CS4K" little-endian */
#define ENUMA_CS4K_CACHE_VERSION   1u
#define ENUMA_CS4K_CACHE_DIR       "/private/var/db/cs4k"
#define ENUMA_CS4K_MIN_LIMIT_BYTES (1024u * 1024u) /* cache blobs >= 1 MiB */

struct enuma_cs4k_cache_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t hash_type;
    uint32_t cs_size;
    uint64_t code_limit;
    uint64_t hash_count;
    uint8_t  cdhash[20];
    uint8_t  reserved[4];
    uint8_t  table_sha256[32];
};

static inline int enuma_cs4k_cache_path(const uint8_t cdhash[20], char *out, size_t out_cap)
{
    static const char hex[] = "0123456789abcdef";
    const char *prefix = ENUMA_CS4K_CACHE_DIR "/";
    const size_t plen = strlen(prefix);
    /* prefix + 40 hex chars + ".cs4k" (5) + NUL (1) */
    if (!cdhash || !out || out_cap < plen + 46u) {
        return -1;
    }
    memcpy(out, prefix, plen);
    size_t pos = plen;
    for (size_t i = 0; i < 20u; ++i) {
        out[pos++] = hex[(cdhash[i] >> 4) & 0xfu];
        out[pos++] = hex[cdhash[i] & 0xfu];
    }
    memcpy(out + pos, ".cs4k", 6u);
    return 0;
}

static inline int enuma_cs4k_cache_tmp_path(const uint8_t cdhash[20],
                                            uint64_t seq,
                                            char *out,
                                            size_t out_cap)
{
    static const char hex[] = "0123456789abcdef";
    const char *prefix = ENUMA_CS4K_CACHE_DIR "/";
    const size_t plen = strlen(prefix);
    /* prefix + 40 hex cdhash + "." (1) + 16 hex seq + ".tmp" (4) + NUL (1) */
    if (!cdhash || !out || out_cap < plen + 62u) {
        return -1;
    }
    memcpy(out, prefix, plen);
    size_t pos = plen;
    for (size_t i = 0; i < 20u; ++i) {
        out[pos++] = hex[(cdhash[i] >> 4) & 0xfu];
        out[pos++] = hex[cdhash[i] & 0xfu];
    }
    out[pos++] = '.';
    for (int shift = 60; shift >= 0; shift -= 4) {
        out[pos++] = hex[(seq >> (unsigned)shift) & 0xfu];
    }
    memcpy(out + pos, ".tmp", 5u);
    return 0;
}

static inline int enuma_cs4k_hdr_valid(const struct enuma_cs4k_cache_hdr *hdr,
                                       uint32_t want_hash_type,
                                       uint32_t want_cs_size,
                                       uint64_t want_code_limit,
                                       uint64_t want_hash_count,
                                       const uint8_t want_cdhash[20],
                                       const uint8_t computed_sha256[32])
{
    if (!hdr || !want_cdhash || !computed_sha256) return 0;
    if (hdr->magic != ENUMA_CS4K_CACHE_MAGIC) return 0;
    if (hdr->version != ENUMA_CS4K_CACHE_VERSION) return 0;
    if (hdr->hash_type != want_hash_type) return 0;
    if (hdr->cs_size != want_cs_size || hdr->cs_size == 0u || hdr->cs_size > 64u) return 0;
    if (hdr->code_limit != want_code_limit) return 0;
    if (hdr->hash_count != want_hash_count || hdr->hash_count == 0u) return 0;
    if (memcmp(hdr->cdhash, want_cdhash, 20u) != 0) return 0;
    if (memcmp(hdr->table_sha256, computed_sha256, 32u) != 0) return 0;
    return 1;
}

static inline uint32_t enuma_cs4k_payload_bytes(const struct enuma_cs4k_cache_hdr *hdr,
                                                uint64_t *out_bytes)
{
    if (!hdr || !out_bytes || hdr->cs_size == 0u) return 0u;
    if (hdr->hash_count > (UINT64_MAX / (uint64_t)hdr->cs_size)) return 0u;
    *out_bytes = hdr->hash_count * (uint64_t)hdr->cs_size;
    return 1u;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_CS4K_CACHE_H */
