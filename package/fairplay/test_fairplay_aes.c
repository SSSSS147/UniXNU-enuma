/* SPDX-License-Identifier: MIT */
static int g_preempt_depth = 0;
static int g_preempt_disables = 0;
static int g_preempt_enables = 0;
#define HAKIOS_FP_PREEMPT_DISABLE() do { ++g_preempt_depth; ++g_preempt_disables; } while (0)
#define HAKIOS_FP_PREEMPT_ENABLE()  do { --g_preempt_depth; ++g_preempt_enables; } while (0)
#include "HakiosFairPlayCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void mock_hw_cbc(const uint8_t rk[HAKIOS_FP_AES128_RK_BYTES],
    const uint8_t *iv, const uint8_t *in, uint8_t *out, size_t len)
{
	assert(g_preempt_depth == 1);
	assert(len > 0u && len <= HAKIOS_FP_PAGE_SIZE && (len & 15u) == 0u);
	uint8_t chain[16];
	uint8_t next_chain[16];
	uint8_t dec[16];
	if (iv != NULL) {
		memcpy(chain, iv, 16u);
	} else {
		memset(chain, 0, sizeof(chain));
	}
	for (size_t off = 0u; off < len; off += 16u) {
		memcpy(next_chain, in + off, 16u);
		hakios_fp_aes128_decrypt_block_rk(rk, next_chain, dec);
		for (unsigned i = 0u; i < 16u; ++i) {
			out[off + i] = (uint8_t)(dec[i] ^ chain[i]);
		}
		memcpy(chain, next_chain, 16u);
	}
}

static void test_preempt_guarded_chunked_hw(void)
{
	static const uint8_t key[16] = {
		0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
		0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
	};
	static const uint8_t iv[16] = {
		0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11,
		0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99,
	};
	enum { kLen = 2u * HAKIOS_FP_PAGE_SIZE + 64u };
	uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
	uint8_t ct[kLen];
	uint8_t sw_out[kLen];
	uint8_t hw_out[kLen];
	for (size_t i = 0; i < kLen; ++i) {
		ct[i] = (uint8_t)((i * 29u + 5u) & 0xffu);
	}
	hakios_fp_aes128_expand_key(key, rk);
	g_hakios_fp_aes_hw_fn = NULL;
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, sw_out, kLen) == HAKIOS_FP_OK);

	/* Disjoint multi-chunk */
	g_preempt_depth = g_preempt_disables = g_preempt_enables = 0;
	hakios_fp_aes128_cbc_decrypt_hw_chunked(mock_hw_cbc, rk, iv, ct, hw_out, kLen);
	assert(g_preempt_depth == 0 && g_preempt_disables == 3 && g_preempt_enables == 3);
	assert(memcmp(sw_out, hw_out, kLen) == 0);

	/* In-place multi-chunk */
	memcpy(hw_out, ct, kLen);
	g_preempt_depth = g_preempt_disables = g_preempt_enables = 0;
	hakios_fp_aes128_cbc_decrypt_hw_chunked(mock_hw_cbc, rk, iv, hw_out, hw_out, kLen);
	assert(g_preempt_depth == 0 && g_preempt_disables == 3 && g_preempt_enables == 3);
	assert(memcmp(sw_out, hw_out, kLen) == 0);

	/* NULL IV multi-chunk */
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, NULL, ct, sw_out, kLen) == HAKIOS_FP_OK);
	g_preempt_depth = g_preempt_disables = g_preempt_enables = 0;
	hakios_fp_aes128_cbc_decrypt_hw_chunked(mock_hw_cbc, rk, NULL, ct, hw_out, kLen);
	assert(g_preempt_depth == 0 && g_preempt_disables == 3 && g_preempt_enables == 3);
	assert(memcmp(sw_out, hw_out, kLen) == 0);
}

static void test_fips197_ecb(void)
{
	/* FIPS-197 Appendix B */
	static const uint8_t key[16] = {
		0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
		0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
	};
	static const uint8_t pt[16] = {
		0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
		0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34,
	};
	static const uint8_t expected_ct[16] = {
		0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
		0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32,
	};
	uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
	uint8_t ct[16];
	uint8_t dec[16];
	hakios_fp_aes128_expand_key(key, rk);
	hakios_fp_aes128_encrypt_block_rk(rk, pt, ct);
	assert(memcmp(ct, expected_ct, 16) == 0);
	hakios_fp_aes128_decrypt_block_rk(rk, ct, dec);
	assert(memcmp(dec, pt, 16) == 0);
}

static void test_cbc_4k_roundtrip_and_hook(void)
{
	static uint8_t key[16] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
	};
	static uint8_t iv[16] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	};
	uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
	uint8_t pt[HAKIOS_FP_PAGE_SIZE];
	uint8_t ct[HAKIOS_FP_PAGE_SIZE];
	uint8_t out[HAKIOS_FP_PAGE_SIZE];

	for (size_t i = 0; i < sizeof(pt); ++i) {
		pt[i] = (uint8_t)((i * 37u + 13u) & 0xffu);
	}
	hakios_fp_aes128_expand_key(key, rk);

	/* CBC encrypt using ECB block primitive */
	uint8_t chain[16];
	memcpy(chain, iv, 16);
	for (size_t off = 0; off < sizeof(pt); off += 16) {
		uint8_t blk[16];
		for (unsigned j = 0; j < 16; ++j) {
			blk[j] = (uint8_t)(pt[off + j] ^ chain[j]);
		}
		hakios_fp_aes128_encrypt_block_rk(rk, blk, ct + off);
		memcpy(chain, ct + off, 16);
	}

	/* Disjoint decrypt */
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, sizeof(ct)) == HAKIOS_FP_OK);
	assert(memcmp(out, pt, sizeof(pt)) == 0);

	/* In-place decrypt */
	memcpy(out, ct, sizeof(ct));
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, out, out, sizeof(out)) == HAKIOS_FP_OK);
	assert(memcmp(out, pt, sizeof(pt)) == 0);

	/* Invalid length rejected */
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, 15u) == HAKIOS_FP_ERR_INVAL);
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, 0u) == HAKIOS_FP_ERR_INVAL);
}

int main(void)
{
	test_fips197_ecb();
	test_cbc_4k_roundtrip_and_hook();
	test_preempt_guarded_chunked_hw();
	printf("PASS test_fairplay_aes\n");
	return 0;
}
