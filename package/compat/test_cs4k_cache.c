/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host C11 ASan+UBSan unit tests for EnumaCs4kCache.h */
#include "EnumaCs4kCache.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    uint8_t cd[20];
    uint8_t sha[32];
    for (unsigned i = 0; i < 20u; ++i) cd[i] = (uint8_t)(0xa0u + i);
    for (unsigned i = 0; i < 32u; ++i) sha[i] = (uint8_t)(0x10u + i);

    char path[128];
    assert(enuma_cs4k_cache_path(cd, path, 10u) == -1);
    assert(enuma_cs4k_cache_path(cd, path, sizeof(path)) == 0);
    assert(strcmp(path, "/private/var/db/cs4k/a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3.cs4k") == 0);

    char tmp1[128], tmp2[128];
    assert(enuma_cs4k_cache_tmp_path(cd, 0x1234ULL, tmp1, 20u) == -1);
    assert(enuma_cs4k_cache_tmp_path(cd, 0x1234ULL, tmp1, sizeof(tmp1)) == 0);
    assert(enuma_cs4k_cache_tmp_path(cd, 0x1235ULL, tmp2, sizeof(tmp2)) == 0);
    assert(strcmp(tmp1, "/private/var/db/cs4k/a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3.0000000000001234.tmp") == 0);
    assert(strcmp(tmp1, tmp2) != 0);

    struct enuma_cs4k_cache_hdr h;
    memset(&h, 0, sizeof(h));
    h.magic = ENUMA_CS4K_CACHE_MAGIC;
    h.version = ENUMA_CS4K_CACHE_VERSION;
    h.hash_type = 2u;
    h.cs_size = 32u;
    h.code_limit = 4096u * 1024u;
    h.hash_count = 1024u;
    memcpy(h.cdhash, cd, 20u);
    memcpy(h.table_sha256, sha, 32u);

    assert(enuma_cs4k_hdr_valid(&h, 2u, 32u, 4096u * 1024u, 1024u, cd, sha) == 1);
    uint64_t bytes = 0u;
    assert(enuma_cs4k_payload_bytes(&h, &bytes) == 1u && bytes == 32768u);

    /* Reject tampered sha256, cdhash, magic, overflow */
    uint8_t bad_sha[32];
    memcpy(bad_sha, sha, 32u);
    bad_sha[0] ^= 1u;
    assert(enuma_cs4k_hdr_valid(&h, 2u, 32u, 4096u * 1024u, 1024u, cd, bad_sha) == 0);
    uint8_t bad_cd[20];
    memcpy(bad_cd, cd, 20u);
    bad_cd[19] ^= 1u;
    assert(enuma_cs4k_hdr_valid(&h, 2u, 32u, 4096u * 1024u, 1024u, bad_cd, sha) == 0);
    h.magic = 0x12345678u;
    assert(enuma_cs4k_hdr_valid(&h, 2u, 32u, 4096u * 1024u, 1024u, cd, sha) == 0);
    h.magic = ENUMA_CS4K_CACHE_MAGIC;
    h.hash_count = UINT64_MAX;
    assert(enuma_cs4k_payload_bytes(&h, &bytes) == 0u);

    printf("test_cs4k_cache: PASS\n");
    return 0;
}
